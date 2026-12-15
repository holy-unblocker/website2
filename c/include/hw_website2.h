/*
 * hw_website2.h - Public header for the C11 holyWisp website2 module (hw_app_module_v1).
 */
#ifndef HW_WEBSITE2_H
#define HW_WEBSITE2_H

#include "holywisp/app.h"

#if defined(__GNUC__) || defined(__clang__)
#define HW_W2_EXPORT __attribute__((visibility("default")))
#else
#define HW_W2_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

HW_W2_EXPORT const hw_app_module *hw_app_module_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* HW_WEBSITE2_H */
