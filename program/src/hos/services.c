/* The service registry: sm:'s GetServiceHandle comes here. Each service lives in its own file
   under hos/services/ as it gets written. */
#include "hos/ipc.h"

#include <string.h>

typedef struct {
    const char *name;
    hos_object *(*open)(struct kernel *k, const char *name);
} service_entry;

hos_object *service_lm(struct kernel *k, const char *name);
hos_object *service_apm(struct kernel *k, const char *name);
hos_object *service_set(struct kernel *k, const char *name);
hos_object *service_applet_oe(struct kernel *k, const char *name);
hos_object *service_fsp_srv(struct kernel *k, const char *name);
hos_object *service_aoc(struct kernel *k, const char *name);
hos_object *service_time(struct kernel *k, const char *name);
hos_object *service_acc(struct kernel *k, const char *name);
hos_object *service_hid(struct kernel *k, const char *name);
hos_object *service_pctl(struct kernel *k, const char *name);
hos_object *service_audren(struct kernel *k, const char *name);

static const service_entry registry[] = {
    {"lm", service_lm},
    {"apm", service_apm},
    {"apm:p", service_apm},
    {"set", service_set},
    {"appletOE", service_applet_oe},
    {"fsp-srv", service_fsp_srv},
    {"aoc:u", service_aoc},
    {"time:u", service_time},
    {"time:a", service_time},
    {"time:s", service_time},
    {"acc:u0", service_acc},
    {"hid", service_hid},
    {"pctl", service_pctl},
    {"audren:u", service_audren},
    {"pctl:a", service_pctl},
    {"pctl:s", service_pctl},
    {"pctl:r", service_pctl},
    {NULL, NULL},
};

hos_object *services_open(struct kernel *k, const char *name)
{
    for (const service_entry *e = registry; e->name; e++)
        if (strcmp(e->name, name) == 0)
            return e->open(k, name);
    return NULL;
}
