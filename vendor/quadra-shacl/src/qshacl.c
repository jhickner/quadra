#define _POSIX_C_SOURCE 200809L

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "internal.h"
#include "pgc.h"
#include "serd/serd.h"
#include "sparql_pg.h"

#include "util.c"
#include "rdf.c"
#include "shapes.c"
#include "compile.c"
#include "sparql.c"
#include "validate.c"
#include "report.c"
