/* a 16-byte union of many members (libc's iwreq_data in mrustc's C): more leaves than one aggregate holds */
struct UmSa { unsigned short family; char data[14]; };
struct UmPt { void *p; unsigned short len, flags; };
struct UmPa { int value; unsigned char fixed, disabled; unsigned short flags; };
union UmU { char name[16]; struct UmPt essid; struct UmPa nwid; unsigned mode; struct UmSa addr; struct UmSa ap;
            struct UmPa a, b, c, d, e, f, g; };
union UmU um_mk_gcc(int v);
int um_get_gcc(union UmU u);
