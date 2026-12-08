#include "iot_smart.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"
#include "rtc_time.h"
#include "water_controller.h"
#include <string.h>
#include "system_config.h"

#include "water_controller.h" //WaterControllerSetFeatureCold
#include "energy_saving_manager.h" //EnergySavingManagerSetTank
#include "device_element_manager.h"
#include "dao_common.h" // DAO_SetDataAsync
#include "IOT_Log.h"
#include "dao/IOT_DaoType.h"
#include "dao/IOT_DaoStorage.h"

#define IOT_SMART_NVS_NAMESPACE "iot_smart"
#define IOT_SMART_NVS_KEY "trigger_bind"

static const char *TAG = "IOT_SMART";

/*=======================================================================================
                                    SCENARIO SMART
========================================================================================*/

typedef struct
{
    UI16 elmId;
    UI16 attrId;
    UI16 actionVal;   // Target state (e.g. 1 for ON, 0 for OFF)
    UI16 reverseTime; // Wait time (in seconds) before reverting
    esp_timer_handle_t timer_handle;
} smart_cmd_ctx_t;

static void iot_handle_action(UI16 elmID, UI16 attrID, UI8 *attrValue, UI16 attrValSize, UI16 delay, UI16 reverse);
static void execute_action(UI16 elmID, UI16 attrID, UI16 attrValue);
static void smart_cmd_reverse_cb(void* arg);
static void smart_cmd_delay_cb(void* arg);

static UI8 *serializeBindCmds(IOT_CoreSmartBlockAttrValueReverseDelayElm_t *attr_list, UI16 cmd_size, UI16 *blob_len)
{
    UI16 total_size = 0;
    for (size_t i = 0; i < cmd_size; i++)
    {
        IOT_CoreSmartBlockAttrValueReverseDelayElm_t *item = &attr_list[i];
        total_size += sizeof(item->reverse);
        total_size += sizeof(item->delay);
        total_size += sizeof(item->elmId);
        total_size += sizeof(item->attrValue.attrId);
        total_size += sizeof(item->attrValue.attrSize);
        total_size += item->attrValue.attrSize;
    }
    *blob_len = total_size;
    UI8 *blob = (UI8 *)malloc(total_size);
    if (!blob)
    {
        IOT_LOGE(TAG, "Fail to allocated blob bind CMD");
        return NULL;
    }
    UI8 *p = blob;
    for (size_t i = 0; i < cmd_size; i++)
    {
        IOT_CoreSmartBlockAttrValueReverseDelayElm_t *item = &attr_list[i];
        memcpy(p, &item->reverse, sizeof(item->reverse)); p += sizeof(item->reverse);
        memcpy(p, &item->delay, sizeof(item->delay)); p += sizeof(item->delay);
        memcpy(p, &item->elmId, sizeof(item->elmId)); p += sizeof(item->elmId);
        memcpy(p, &item->attrValue.attrId, sizeof(item->attrValue.attrId)); p += sizeof(item->attrValue.attrId);
        memcpy(p, &item->attrValue.attrSize, sizeof(item->attrValue.attrSize)); p += sizeof(item->attrValue.attrSize);
        memcpy(p, item->attrValue.attrValue, item->attrValue.attrSize); p += item->attrValue.attrSize;
    }
    
    return blob;
}

_bool IotSmartSetBindCmd(IOT_CoreSmartEventBindCmdData_t *data)
{
    if (data == NULL)
        return D_FALSE;

    // 1. Calculate total buffer size
    UI16 linkedId_len = data->linkedId ? strlen(data->linkedId) + 1 : 0; // (includes \0)

    size_t total_size = 0; // = sizeof(UI16) * 6; // smid, eid, rootEid, prtc, filter, cmdSize
    total_size += sizeof(data->smid);
    total_size += sizeof(data->eid);
    total_size += sizeof(data->rootEid);
    total_size += sizeof(data->prtc);
    total_size += sizeof(data->filter);
    total_size += sizeof(data->cmdSize);
    total_size += sizeof(UI16); // linkedId_len
    total_size += linkedId_len;     // linkedId string (includes \0)
    UI16 blob_len = 0;
    UI8 *blob = serializeBindCmds(data->attrValueList, data->cmdSize, &blob_len);
    if (!blob)
    {
        return D_FALSE;
    }
    total_size += blob_len;

    // 2. Allocate buffer
    UI8 *buffer = (UI8 *)malloc(total_size);
    if (!buffer)
        return D_FALSE;

    // 3. Serialize data
    UI8 *ptr = buffer;

    // Fixed fields
    memcpy(ptr, &data->smid, sizeof(data->smid)); ptr += sizeof(data->smid);
    memcpy(ptr, &data->eid, sizeof(data->eid)); ptr += sizeof(data->eid);
    memcpy(ptr, &data->rootEid, sizeof(data->rootEid)); ptr += sizeof(data->rootEid);
    memcpy(ptr, &data->prtc, sizeof(data->prtc)); ptr += sizeof(data->prtc);
    memcpy(ptr, &data->filter, sizeof(data->filter)); ptr += sizeof(data->filter);
    memcpy(ptr, &data->cmdSize, sizeof(data->cmdSize)); ptr += sizeof(data->cmdSize);

    // Dynamic field: linkedId
    memcpy(ptr, &linkedId_len, sizeof(UI16)); ptr += sizeof(UI16);
    if (linkedId_len > 0)
    {
        memcpy(ptr, data->linkedId, linkedId_len);
        ptr += linkedId_len;
    }
    // Array of commands
    memcpy(ptr, blob, blob_len);

    // 4. Save to NVS
    char key[16];
    snprintf(key, sizeof(key), "%04X", data->smid);

    // Using Async version to avoid blocking event handler task
    esp_err_t err = DAO_SetDataAsync(IOT_SMART_NVS_NAMESPACE, key, IOT_DAO_BLOB, buffer, total_size);

    free(buffer);
    free(blob);
    return (err == ESP_OK) ? D_TRUE : D_FALSE;
}

_bool IotSmartDeleteCmdBinding(UI16 smid)
{
    char key[16];
    snprintf(key, sizeof(key), "%04X", smid);
    // Remove specifically from the smart_cmd namespace
    esp_err_t err = DAO_RemoveDataByKeyAsync(IOT_SMART_NVS_NAMESPACE, key);
    char enable_key[16];
    snprintf(enable_key, sizeof(enable_key), "E%04X", smid);
    (void)DAO_RemoveDataByKeyAsync(IOT_SMART_NVS_NAMESPACE, enable_key);
    return (err == ESP_OK) ? D_TRUE : D_FALSE;
}

_bool IotSmartScenarioEnable(UI16 smid, UI8 enable)
{
    char key[16];
    UI8 value = enable ? 1U : 0U;
    snprintf(key, sizeof(key), "E%04X", smid);
    return DAO_SetData(IOT_SMART_NVS_NAMESPACE, key, IOT_DAO_BLOB,
                       &value, sizeof(value)) == ESP_OK ? D_TRUE : D_FALSE;
}

static _bool IotSmartScenarioIsEnabled(UI16 smid)
{
    char key[16];
    UI8 *value = NULL;
    UI16 len = 0;
    snprintf(key, sizeof(key), "E%04X", smid);
    esp_err_t err = DAO_GetData(IOT_SMART_NVS_NAMESPACE, key, IOT_DAO_BLOB,
                                (void **)&value, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_NOT_FOUND)
    {
        free(value);
        return D_TRUE; // Existing command bindings predate the enable flag.
    }
    if (err != ESP_OK || value == NULL || len != sizeof(UI8))
    {
        free(value);
        return D_FALSE;
    }
    _bool enabled = value[0] ? D_TRUE : D_FALSE;
    free(value);
    return enabled;
}

_bool IotSmartExecuteCmd(UI16 smid)
{
    if (!IotSmartScenarioIsEnabled(smid))
    {
        IOT_LOGI(TAG, "Scenario SMID=%04X is disabled; skipping command", smid);
        return D_TRUE;
    }

    char key[16];
    snprintf(key, sizeof(key), "%04X", smid);

    UI8 *buffer = NULL;
    UI16 len = 0;

    // Get from NVS
    esp_err_t err = DAO_GetData(IOT_SMART_NVS_NAMESPACE, key, IOT_DAO_BLOB, (void **)&buffer, &len);
    if (err != ESP_OK || buffer == NULL)
    {
        IOT_LOGE(TAG, "Not found BIND_CMD for SMID=%04X in storage", smid);
        return D_FALSE;
    }

    // Deserialize and Execute
    UI8 *ptr = buffer;
    UI16 parsed_smid, eid, rootEid, prtc, filter, cmdSize, linkedId_len;

    if (len < sizeof(UI16) * 7)
    {
        free(buffer);
        return D_FALSE;
    }

    // Read fixed fields
    memcpy(&parsed_smid, ptr, sizeof(UI16)); ptr += sizeof(UI16);
    memcpy(&eid, ptr, sizeof(UI16)); ptr += sizeof(UI16);
    memcpy(&rootEid, ptr, sizeof(UI16)); ptr += sizeof(UI16);
    memcpy(&prtc, ptr, sizeof(UI16)); ptr += sizeof(UI16);
    memcpy(&filter, ptr, sizeof(UI16)); ptr += sizeof(UI16);
    memcpy(&cmdSize, ptr, sizeof(UI16)); ptr += sizeof(UI16);

    memcpy(&linkedId_len, ptr, sizeof(UI16)); ptr += sizeof(UI16);
    if (linkedId_len > 0)
    {
        ptr += linkedId_len; // skip linkedId string
    }

    IOT_LOGI(TAG, "Executing %d actions for SMID=%04X...", cmdSize, parsed_smid);

    for (UI16 i = 0; i < cmdSize; i++)
    {
        UI16 reverse, delay, elmId, attrId, attrSize;
        memcpy(&reverse, ptr, sizeof(UI16)); ptr += sizeof(UI16);
        memcpy(&delay, ptr, sizeof(UI16)); ptr += sizeof(UI16);
        memcpy(&elmId, ptr, sizeof(UI16)); ptr += sizeof(UI16);
        memcpy(&attrId, ptr, sizeof(UI16)); ptr += sizeof(UI16);
        memcpy(&attrSize, ptr, sizeof(UI16)); ptr += sizeof(UI16);

        UI8 *attrValuePtr = ptr;
        if (attrSize > 0)
        {
            ptr += attrSize;
        }
        // Execute Action ...
        IOT_LOGI(TAG, " -> EXE Action [%d]: Elm %04x, Delay=%ds, ReverseAfter=%ds",
                 i, elmId, delay, reverse);
        iot_handle_action(elmId, attrId, attrValuePtr, attrSize, delay, reverse);
    }

    free(buffer);
    return D_TRUE;
}

// Callback when 'delay' expires
static void smart_cmd_delay_cb(void* arg) {
    smart_cmd_ctx_t *ctx = (smart_cmd_ctx_t *)arg;
    
    // 1. Execute the main action after delay

    execute_action(ctx->elmId, ctx->attrId, ctx->actionVal);
    
    // Clear current timer handle
    esp_timer_delete(ctx->timer_handle);
    ctx->timer_handle = NULL;
    
    // 2. If reverse is needed, start reverse timer now
    if (ctx->reverseTime > 0) {
        esp_timer_create_args_t rev_args = {
            .callback = &smart_cmd_reverse_cb,
            .arg = ctx,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "smart_reverse",
            .skip_unhandled_events = false
        };
        esp_timer_create(&rev_args, &ctx->timer_handle);
        esp_timer_start_once(ctx->timer_handle, ctx->reverseTime * 1000000ULL); // microsec
        IOT_LOGI(TAG, "Started reverse timer for %d seconds", ctx->reverseTime);
    } else {
        free(ctx); // No reverse needed, context is done
    }
}

// Callback when 'reverse' expires
static void smart_cmd_reverse_cb(void* arg) {
    smart_cmd_ctx_t *ctx = (smart_cmd_ctx_t *)arg;
    
    // 1. Reverse the action (1 -> 0, 0 -> 1)
    UI16 revVal = (ctx->actionVal == 0) ? 1 : 0;
    UI16 attrId = ATTR_ONOFF; // Assuming reversing only applies to ON/OFF actions
    execute_action(ctx->elmId, attrId, revVal);
    
    // 2. Cleanup
    esp_timer_delete(ctx->timer_handle);
    free(ctx);
}


static void iot_handle_action(UI16 elmID, UI16 attrID, UI8 *attrValue, UI16 attrValSize, UI16 delay, UI16 reverse)
{    
    // Execute Action
    if ((attrID == ATTR_ONOFF || attrID == ATTR_TEMP_SET) && attrValSize == 2)
    {
        UI16 action_value = (attrValue[0] << 8) | attrValue[1];
        IOT_LOGI(TAG, " -> TargetAction=%d", action_value);

        if (delay == 0 && reverse == 0)
        {
            // No timers needed, execute immediately
            execute_action(elmID, attrID, action_value);
        }
        else
        {
            // Timers required, allocate context
            smart_cmd_ctx_t *ctx = (smart_cmd_ctx_t *)malloc(sizeof(smart_cmd_ctx_t));
            if (ctx)
            {
                ctx->elmId = elmID;
                ctx->attrId = attrID;
                ctx->actionVal = action_value;
                ctx->reverseTime = reverse;
                ctx->timer_handle = NULL;

                if (delay > 0)
                {
                    // Start Delay Timer FIRST
                    esp_timer_create_args_t del_args = {
                        .callback = &smart_cmd_delay_cb,
                        .arg = ctx,
                        .dispatch_method = ESP_TIMER_TASK,
                        .name = "smart_delay",
                        .skip_unhandled_events = false};
                    esp_timer_create(&del_args, &ctx->timer_handle);
                    esp_timer_start_once(ctx->timer_handle, delay * 1000000ULL);
                    IOT_LOGI(TAG, "Started delay timer for %d seconds", delay);
                }
                else
                {
                    // Delay is 0, execute immediately THEN start Reverse Timer
                    execute_action(elmID, attrID, action_value);

                    esp_timer_create_args_t rev_args = {
                        .callback = &smart_cmd_reverse_cb,
                        .arg = ctx,
                        .dispatch_method = ESP_TIMER_TASK,
                        .name = "smart_reverse",
                        .skip_unhandled_events = false};
                    esp_timer_create(&rev_args, &ctx->timer_handle);
                    esp_timer_start_once(ctx->timer_handle, reverse * 1000000ULL);
                    IOT_LOGI(TAG, "Started reverse timer for %d seconds", reverse);
                }
            }
            else
            {
                IOT_LOGE(TAG, "Failed to allocate memory for smart scene timers");
            }
        }
    }
    else
    {
        IOT_LOGW(TAG, " ----> Unsupported Action: AttrId=%04x", attrID);
    }
}


static void execute_action(UI16 elmID, UI16 attrID, UI16 attrValue){
    IOT_LOGW(TAG, "Executing action: ElmID=%04x, AttrID=%04x, Value=%d", elmID, attrID, attrValue);
    if(attrID == ATTR_ONOFF)
    {
        UI8 onoff = (UI8)attrValue;
        if(elmID == ELEMENT_ID_4)
        {
            EnergySavingManagerSetTank(ENERGY_SAVING_TANK_HOT, onoff, 0xFF,
                                                    (UI64)(esp_timer_get_time() / 1000000ULL));
        }else if(elmID == ELEMENT_ID_5)
        {
            EnergySavingManagerSetTank(ENERGY_SAVING_TANK_COLD, onoff, 0xFF,
                                           (UI64)(esp_timer_get_time() / 1000000ULL));
        }
    }
    else if(attrID == ATTR_TEMP_SET)
    {
        if(elmID == ELEMENT_ID_4)
        {
            if(TankFaulted(ENERGY_SAVING_TANK_HOT) == D_FALSE)
            {
                UI16 temperature = (UI16)attrValue;
                WaterControllerSetFeatureHot(1, temperature);
            }
        }else if(elmID == ELEMENT_ID_5)
        {
            if(TankFaulted(ENERGY_SAVING_TANK_COLD) == D_FALSE)
            {
                UI16 temperature = (UI16)attrValue;
                WaterControllerSetFeatureCold(1, temperature);
            }
        }
    }
}



/*=======================================================================================
                                    SMART TRIGGER 
========================================================================================*/

#define MAX_NUM_IOT_SMART 5

typedef struct
{
    UI8 is_used;
    UI16 ro_flushing_time_s;
    struct
    {
        UI16 smid;
        UI8 enable;
    } bindTriggerElmInfo;
    struct
    {
        UI16 timeStart;
        UI16 timeStop;
        UI8 weekDay;
    } bindTriggerMix;
} SmartTriggerBindCmd;

SmartTriggerBindCmd s_smart[MAX_NUM_IOT_SMART];

_bool IotSmartSave(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(IOT_SMART_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK)
    {
        return D_FALSE;
    }

    err = nvs_set_blob(handle, IOT_SMART_NVS_KEY, s_smart, sizeof(s_smart));
    if (err == ESP_OK)
    {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    return (err == ESP_OK) ? D_TRUE : D_FALSE;
}

void IotSmartInit(void)
{
    memset(s_smart, 0, sizeof(s_smart));

    nvs_handle_t handle;
    if (nvs_open(IOT_SMART_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
    {
        return;
    }

    size_t stored_size = sizeof(s_smart);
    esp_err_t err = nvs_get_blob(handle, IOT_SMART_NVS_KEY, s_smart, &stored_size);
    nvs_close(handle);

    if (err != ESP_OK || stored_size != sizeof(s_smart))
    {
        // Keep the zero-initialized defaults if the key is absent or has an old format.
        memset(s_smart, 0, sizeof(s_smart));
        for (UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
        {
            SmartTriggerBindCmd *sm_temp = &s_smart[i];
            sm_temp->ro_flushing_time_s = 600; // default 10 minutes
        }
    }
}

_bool IOTSmartClear(void)
{
    nvs_handle_t handle;
    if (nvs_open(IOT_SMART_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
        return D_FALSE;
    esp_err_t err = nvs_erase_key(handle, IOT_SMART_NVS_KEY); 
    if(err == ESP_ERR_NVS_NOT_FOUND)
    {
        ESP_LOGW("SMART", "Key %s not found in namespace %s (nothing to erase)", IOT_SMART_NVS_KEY, IOT_SMART_NVS_NAMESPACE);
        nvs_close(handle);
        return D_FALSE;
    }
    if(err != ESP_OK)
    {
        ESP_LOGE("SMART", "Error erasing key %s: %s", IOT_SMART_NVS_KEY, esp_err_to_name(err));
        nvs_close(handle);
        return D_FALSE;  
    }
    err = nvs_commit(handle);
    nvs_close(handle);
    return err == ESP_OK ? D_TRUE : D_FALSE;
}

_bool IotSmartBindCommand(IOT_CoreSmartEventBindTriggerData_t *data)
{
    for (UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
    {
        SmartTriggerBindCmd *sm_temp = &s_smart[i];
        UI16 smid = sm_temp->bindTriggerElmInfo.smid;
        // Override
        if(smid == data->bindTriggerElmInfo.smid && sm_temp->is_used == 1)
        {
            sm_temp->is_used = 1;
            // sm_temp->bindTriggerElmInfo.enable = 1;
            sm_temp->bindTriggerElmInfo.smid = data->bindTriggerElmInfo.smid;
            sm_temp->bindTriggerMix.timeStart = data->timeStart;
            sm_temp->bindTriggerMix.timeStop = data->timeStop;
            sm_temp->bindTriggerMix.weekDay = data->weekDay;
            return IotSmartSave();
        }
    }

    for (UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
    {
        SmartTriggerBindCmd *sm_temp = &s_smart[i];

        if(!sm_temp->is_used)
        {
            sm_temp->is_used = 1;
            sm_temp->bindTriggerElmInfo.enable = 1;
            sm_temp->bindTriggerElmInfo.smid = data->bindTriggerElmInfo.smid;
            sm_temp->bindTriggerMix.timeStart = data->timeStart;
            sm_temp->bindTriggerMix.timeStop = data->timeStop;
            sm_temp->bindTriggerMix.weekDay = data->weekDay;
            return IotSmartSave();
        }
    }
    return D_FALSE; // full
}

_bool IotSmartUnBindCommand(UI16 smid)
{
    for (UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
    {
        SmartTriggerBindCmd *sm_temp = &s_smart[i];
        // WARNING (B4): this local 'smid' shadows the parameter, so the check below compares the
        // slot with itself (always true). The FIRST used slot is unbound, not the requested smid.
        // done
        if(smid == sm_temp->bindTriggerElmInfo.smid && sm_temp->is_used == 1)
        {
            sm_temp->is_used = 0;
            sm_temp->bindTriggerElmInfo.enable = 0;
            return IotSmartSave();
        }
    }

    return D_FALSE; // not found smid
}

_bool IotSmartEnableCommand(UI16 smid, UI8 enable)
{
    for (UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
    {
        SmartTriggerBindCmd *sm_temp = &s_smart[i];
        // WARNING (B4): this local 'smid' shadows the parameter, so the check below compares the
        // slot with itself (always true). The FIRST used slot is enabled/disabled, not the requested smid.
        //done
        if(smid == sm_temp->bindTriggerElmInfo.smid && sm_temp->is_used == 1)
        {
            sm_temp->bindTriggerElmInfo.enable = enable;
            return IotSmartSave();
        }
    }

    return D_FALSE; // not found smid
}

_bool IOTSetRoFlushingTime(UI16 smid, UI16 time_s)
{
    for (UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
    {
        SmartTriggerBindCmd *sm_temp = &s_smart[i];
        if(smid == sm_temp->bindTriggerElmInfo.smid && sm_temp->is_used == 1)
        {
            sm_temp->ro_flushing_time_s = time_s;
            return IotSmartSave();
        }
    }

    return D_FALSE; // not found smid
}

// WARNING (B5): nothing calls IotSmartEvaluateCondition(), and ro_flushing_time_s is never set
// (IotSmartBindCommand does not fill it), so the scheduled RO flushing never runs. If it is
// called later, note it fires on every call inside [timeStart, timeStop] with a 0 s duration.
// NOTE: This function is already called in AppTask().
// done
void IotSmartEvaluateCondition(void)
{
    INT year, hour, min, wday;
    GetNowTime(&year, &hour, &min, &wday);
    if(year < 126) return;
    if(WaterProfileGetStatus(RO_STATUS) == RO_STATUS_FLUSHING) return;
    INT count_min = hour * 60 + min;
    for(UI8 i = 0; i < MAX_NUM_IOT_SMART; i++)
    {
        SmartTriggerBindCmd *sm_temp = &s_smart[i];
        if(sm_temp->is_used == 1 && sm_temp->bindTriggerElmInfo.enable \
           && count_min >= sm_temp->bindTriggerMix.timeStart && count_min <= sm_temp->bindTriggerMix.timeStop \
           && (sm_temp->bindTriggerMix.weekDay == 0x00 || 1<<wday & sm_temp->bindTriggerMix.weekDay))
        {
            WaterControllerStartROFlushing((UI16)SystemConfigGetFlushSecond());
            return;
        }
    }
}
