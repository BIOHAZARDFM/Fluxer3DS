#pragma once
#include <stddef.h>

int voice_message_record_and_send(const char *channel_id,
                                  const char *session_token,
                                  char *status, size_t status_size);
