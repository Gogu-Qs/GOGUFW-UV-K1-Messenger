
#ifdef VERSION_STRING
    #define VER     " "VERSION_STRING
#else
    #define VER     ""
#endif

#ifdef ENABLE_FEAT_F4HWN
    const char Version[]         = AUTHOR_STRING_2 " " VERSION_STRING_2;
    extern const char DisplayVersion[sizeof(Version)] __attribute__((alias("Version")));
    const char Edition[]         = EDITION_STRING;
    const char BuildDate[]       = "";
    extern const char BuildTime[sizeof(BuildDate)] __attribute__((alias("BuildDate")));
    extern const char BuildCommit[sizeof(BuildDate)] __attribute__((alias("BuildDate")));
#else
    const char Version[]      = AUTHOR_STRING VER;
#endif

#ifdef ENABLE_FEAT_F4HWN
extern const char UART_Version[sizeof(Version)] __attribute__((alias("Version")));
#else
const char UART_Version[] = AUTHOR_STRING_2 " " VERSION_STRING_2;
#endif
