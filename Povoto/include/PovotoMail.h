#ifndef POVOTOMAIL_H
#define POVOTOMAIL_H

#include <Arduino.h>

// Queues a plain-text e-mail for the mail task and returns immediately.
// Returns false when the queue is full or the task could not be started.
bool queuePovotoMail(const char *subject, const String &body);

// Loads the recipients (record file /store/mailto.bin) and adds their field to the
// Connection settings page (/wifi). Call after povotoWiFiInit().
void povotoMailInit();
// Factory reset: back to the default recipient of IOTK_SimpleMail.
void povotoMailFactoryReset();

#endif // POVOTOMAIL_H
