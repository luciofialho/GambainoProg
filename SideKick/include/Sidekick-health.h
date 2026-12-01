#pragma once
#include <stddef.h>
#include <stdint.h>
void healthBegin();
void healthReceive(const char *payload, const uint8_t *mac);
void healthProcess();
void healthSendMail(); // LogSend only: SMTP and HTTPS never run concurrently.
// Loads the mail recipients (NVS) and adds their field to the /wifi page.
void registerMailSettings();
void healthSerial(const char *payload);
void healthStatus(char *out, size_t size);
