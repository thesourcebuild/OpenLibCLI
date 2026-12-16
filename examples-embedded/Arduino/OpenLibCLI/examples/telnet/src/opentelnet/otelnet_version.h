/**
 * @file otelnet_version.h
 * @brief OpenTelnet's version. Generated from the version file by
 *        scripts/gen_version_header.py: change the version there, not here.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_VERSION_H
#define OTELNET_VERSION_H

/**
 * @brief Major version. From 1.0, a new major version may change the API; before 1.0, a new
 *        minor version may.
 */
#define OTELNET_VERSION_MAJOR 0U

/** @brief Minor version. */
#define OTELNET_VERSION_MINOR 2U

/** @brief Patch version. */
#define OTELNET_VERSION_PATCH 0U

/** @brief The version as one number, 0xMMmmpp, to compare in the preprocessor. */
#define OTELNET_VERSION_NUMBER                                                                 \
  ((OTELNET_VERSION_MAJOR << 16) | (OTELNET_VERSION_MINOR << 8) | OTELNET_VERSION_PATCH)

/** @brief The version as text. */
#define OTELNET_VERSION_STRING "0.2.0"

#endif /* OTELNET_VERSION_H */

/*################################### END OF FILE ######################################*/
