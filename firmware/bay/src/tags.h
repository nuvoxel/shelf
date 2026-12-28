// The tags in the loop's field: which are there, and what is on them.
#pragma once
#include <stdint.h>
void tags_begin();
bool tags_ok();
int  tags_count();
void tags_poll();                          // one round; blocks for a fraction of a second, longer while reading
void tags_rescan();                        // forget them all and read them again
void tags_keys(const uint8_t *msg);        // SP_MSG_KEYS
void tags_no_keys(const uint8_t uid[4]);
