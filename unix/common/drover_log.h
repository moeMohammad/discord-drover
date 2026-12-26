#ifndef DROVER_LOG_H
#define DROVER_LOG_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void drover_log_init(void);
bool drover_log_enabled(void);
void drover_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif

#endif /* DROVER_LOG_H */
