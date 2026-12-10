// A goc package published as a module ships an assembly file for each
// target arch, so Go accepts the bodyless declarations: goc go cannot
// write goc_marker_<arch>.s into the read-only module cache.
#include "textflag.h"

TEXT ·gocMarker(SB), NOSPLIT|NOFRAME, $0-0
	RET
