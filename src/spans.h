/* spans.h - cells to be drawn differently: search matches, a link, the copy
 * cursor. Whoever knows about them lists them; drawing only colors them.
 *
 * Thread: -.  Locks: -.  Owns: nothing. */
#ifndef BERTH_SPANS_H
#define BERTH_SPANS_H

typedef enum { SPAN_MATCH, SPAN_CURRENT, SPAN_LINK, SPAN_CURSOR } SpanKind;
typedef struct { int row, x0, x1; SpanKind kind; } Span; /* viewport cells, inclusive */

#endif
