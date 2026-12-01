#pragma once
// What a linked executable's strip command looks like in a generated Makefile on the host that generated it: macOS strips with -x (the
// exported global symbols stay: an executable's operator new/delete replacements are bound through them), other hosts with a plain strip.
#ifdef __APPLE__
#define SIGHMAKE_TEST_STRIP_OPT "-x "
#else
#define SIGHMAKE_TEST_STRIP_OPT ""
#endif
#define SIGHMAKE_TEST_STRIP "$(STRIP) " SIGHMAKE_TEST_STRIP_OPT "$@"
