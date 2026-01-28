#include "app_offline_queue.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_spiffs.h"
#include "cJSON.h"

static const char *TAG = "OFFLINE";
static const char *QUEUE_PATH = "/spiffs/offline_queue.txt";
static const char *TMP_PATH = "/spiffs/offline_queue.tmp";

esp_err_t offline_queue_init(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = NULL,
        .max_files = 5,
        .format_if_mount_failed = true,
    };

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    size_t total = 0;
    size_t used = 0;
    ret = esp_spiffs_info(NULL, &total, &used);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "SPIFFS size: total=%u, used=%u", (unsigned)total, (unsigned)used);
    }
    return ESP_OK;
}

esp_err_t offline_queue_enqueue(const char *topic, const char *payload)
{
    if (!topic || !payload) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(root, "topic", topic);
    cJSON_AddStringToObject(root, "payload", payload);

    char *line = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!line) {
        return ESP_ERR_NO_MEM;
    }

    FILE *f = fopen(QUEUE_PATH, "a");
    if (!f) {
        cJSON_free(line);
        return ESP_FAIL;
    }

    fprintf(f, "%s\n", line);
    fclose(f);
    cJSON_free(line);
    return ESP_OK;
}

int offline_queue_flush(esp_mqtt_client_handle_t client)
{
    if (!client) {
        return 0;
    }

    FILE *in = fopen(QUEUE_PATH, "r");
    if (!in) {
        return 0;
    }

    FILE *out = fopen(TMP_PATH, "w");
    if (!out) {
        fclose(in);
        return 0;
    }

    char line[512];
    int sent = 0;
    while (fgets(line, sizeof(line), in)) {
        cJSON *root = cJSON_Parse(line);
        if (!root) {
            fputs(line, out);
            continue;
        }

        const cJSON *topic = cJSON_GetObjectItemCaseSensitive(root, "topic");
        const cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
        if (!cJSON_IsString(topic) || !cJSON_IsString(payload)) {
            cJSON_Delete(root);
            fputs(line, out);
            continue;
        }

        int msg_id = esp_mqtt_client_publish(client, topic->valuestring,
                                             payload->valuestring, 0, 1, 0);
        if (msg_id == -1) {
            cJSON_Delete(root);
            fputs(line, out);
            continue;
        }

        sent++;
        cJSON_Delete(root);
    }

    fclose(in);
    fclose(out);

    remove(QUEUE_PATH);
    rename(TMP_PATH, QUEUE_PATH);
    return sent;
}
