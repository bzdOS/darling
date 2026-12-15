/* CoreTextExtras shares the CoreText behaviour.
 * This image reexports CoreText, so the constants it uses are CoreText's own:
 * declaring them extern instead of defining them keeps one source of truth
 * (a definition here would shadow the reexport target; nm-audit.py is the gate). */
#define BEHAVIOR_REEXPORTED 1
#include "../CoreText/coretext.c"
