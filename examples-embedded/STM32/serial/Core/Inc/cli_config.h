/**
 * @file cli_config.h
 * @brief OpenLibCLI configuration for this demo: the engine's embedded profile.
 *
 * The project defines CLI_BUILD_CONFIG_HEADER_ENABLED, so cli.h includes "cli_config.h"
 * from the include path, which finds this file (the engine's cli/config folder is not on
 * this project's include path). See docs/How_to_build.md, "Custom configuration".
 */

#include "../../../../../cli/config/cli_embedded_config.h"
