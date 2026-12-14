/* alps_core_log(): the one piece of the Rust core (AlpsCoreRust) that has to be C. ops.log takes a va_list, and
 * Rust cannot build one, so the core calls this variadic function, which forwards to ops.log. */

#include "AlpsCore.h"

void alps_core_log(struct alps_core* core, const char* fmt, ...) {
    if (!core->ops.log)
        return;
    va_list args;
    va_start(args, fmt);
    core->ops.log(core->ops.ctx, fmt, args);
    va_end(args);
}
