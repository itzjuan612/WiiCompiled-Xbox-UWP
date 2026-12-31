// Compiled per user rather than into the shared runtime archive.
extern const char* const kMkwSetupVersion =
#if defined(MKW_SETUP_VERSION)
    MKW_SETUP_VERSION;
#else
    "";
#endif

// MKW100's own version: VERSION.txt, then +day-commit of the checkout if git knew them (Build-MKW100.ps1), or empty.
extern const char* const kMkw100Version;
extern const char* const kMkw100Version =
#if defined(MKW100_VERSION)
    MKW100_VERSION;
#else
    "";
#endif
