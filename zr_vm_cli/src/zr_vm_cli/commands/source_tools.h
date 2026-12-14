#ifndef ZR_CLI_SOURCE_TOOLS_H
#define ZR_CLI_SOURCE_TOOLS_H
int ZrCli_NewPlugin(const char *name);
int ZrCli_NewProject(const char *name);
int ZrCli_FormatFile(const char *path);
int ZrCli_Lint(const char *path, const char *configPath, int fix);
#endif
