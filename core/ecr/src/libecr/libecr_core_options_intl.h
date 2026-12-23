#ifndef ECR_CORE_OPTIONS_INTL_H__
#define ECR_CORE_OPTIONS_INTL_H__

#include <ecr_api.h>

/*
 ********************************
 * VERSION: 1.3
 ********************************
 *
 * - 1.3: Move translations to libecr_core_options_intl.h
 *        - libecr_core_options_intl.h includes BOM and utf-8
 *          fix for MSVC 2010-2013
 *        - Added HAVE_NO_LANGEXTRA flag to disable translations
 *          on platforms/compilers without BOM support
 * - 1.2: Use core options v1 interface when
 *        ECR_ENVIRONMENT_GET_CORE_OPTIONS_VERSION is >= 1
 *        (previously required ECR_ENVIRONMENT_GET_CORE_OPTIONS_VERSION == 1)
 * - 1.1: Support generation of core options v0 ecr_core_option_value
 *        arrays containing options with a single value
 * - 1.0: First commit
*/

#ifdef __cplusplus
extern "C" {
#endif

/*
 ********************************
 * Core Option Definitions
 ********************************
*/

/* ECR_LANGUAGE_JAPANESE */

/* ECR_LANGUAGE_FRENCH */

/* ECR_LANGUAGE_SPANISH */

/* ECR_LANGUAGE_GERMAN */

/* ECR_LANGUAGE_ITALIAN */

/* ECR_LANGUAGE_DUTCH */

/* ECR_LANGUAGE_PORTUGUESE_BRAZIL */

/* ECR_LANGUAGE_PORTUGUESE_PORTUGAL */

/* ECR_LANGUAGE_RUSSIAN */

/* ECR_LANGUAGE_KOREAN */

/* ECR_LANGUAGE_CHINESE_TRADITIONAL */

/* ECR_LANGUAGE_CHINESE_SIMPLIFIED */

/* ECR_LANGUAGE_ESPERANTO */

/* ECR_LANGUAGE_POLISH */

/* ECR_LANGUAGE_VIETNAMESE */

/* ECR_LANGUAGE_ARABIC */

/* ECR_LANGUAGE_GREEK */

/* ECR_LANGUAGE_TURKISH */

#ifdef __cplusplus
}
#endif

#endif
