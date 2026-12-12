/* Host driver of the advge script core (lib/advge/script.c): host SCRIPT [CHOICES]
 * Compiles SCRIPT and runs it, printing one line per event. CHOICES is a string of digits, one per menu
 * (the 0-based choice among those shown). A 's' in CHOICES saves the VM at the next event and a 'l' loads
 * that save (the event then runs again). Prints "error LINE: MESSAGE" when the script does not compile. */
#include <foundation/libadvge.h>
#include <stdio.h>
#include <stdlib.h>

static adv_script sc;
static adv_vm vm;
static uint8_t save[16384];
static uint32_t save_len;

static const char *tr(int32_t t) { return t == ADV_TR_FADE ? " with fade" : ""; }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    static char src[1 << 20];
    size_t len = fread(src, 1, sizeof src, f);
    fclose(f);
    adv_error err;
    if (adv_compile(&sc, src, (uint32_t)len, &err) < 0) {
        printf("error %d: %s\n", (int)err.line, err.message);
        return 0;
    }
    const char *choices = argc > 2 ? argv[2] : "";
    adv_vm_init(&vm, &sc, 12345);
    char text[512];
    for (int steps = 0; steps < 1000; steps++) {
        adv_event ev;
        int32_t type = adv_vm_next(&vm, &ev);
        while (*choices == 's' || *choices == 'l') {
            if (*choices == 's') {
                save_len = adv_vm_save(&vm, ev.pc, save, sizeof save);
                printf("saved %u\n", (unsigned)save_len);
            } else {
                int32_t got = adv_vm_load(&vm, save, save_len);
                printf("loaded %d\n", (int)got);
                type = adv_vm_next(&vm, &ev);
            }
            choices++;
        }
        switch (type) {
        case ADV_EV_SAY:
            adv_format(&vm, ev.b, text, sizeof text);
            printf("say %s: %s\n", ev.a >= 0 ? adv_str(&sc, sc.chr[ev.a].name) : ev.c >= 0 ? adv_str(&sc, ev.c) : "-", text);
            break;
        case ADV_EV_MENU:
            if (ev.b >= 0) {
                adv_format(&vm, ev.b, text, sizeof text);
                printf("caption %s\n", text);
            }
            for (int32_t i = 0; i < ev.nchoice; i++) {
                adv_format(&vm, ev.choice[i], text, sizeof text);
                printf("choice %d: %s\n", (int)i, text);
            }
            if (!*choices) { printf("no choice left\n"); return 0; }
            printf("choose %c\n", *choices);
            adv_vm_choose(&vm, *choices++ - '0');
            break;
        case ADV_EV_SCENE:
            printf("scene %s%s\n", ev.a >= 0 ? adv_str(&sc, sc.image[ev.a].name) : "black", tr(ev.b));
            break;
        case ADV_EV_SHOW:
            printf("show %s pos %d%s\n", adv_str(&sc, sc.image[ev.a].name), (int)ev.c, tr(ev.b));
            break;
        case ADV_EV_HIDE:
            printf("hide %s%s\n", adv_str(&sc, sc.tag_name[ev.a]), tr(ev.b));
            break;
        case ADV_EV_PAUSE: printf("pause %d\n", (int)ev.a); break;
        case ADV_EV_WINDOW: printf("window %d\n", (int)ev.a); break;
        case ADV_EV_MODE: printf("mode %d\n", (int)ev.a); break;
        case ADV_EV_NVL_CLEAR: printf("nvl clear\n"); break;
        case ADV_EV_MUSIC: printf("music %s\n", ev.a >= 0 ? adv_str(&sc, ev.a) : "stop"); break;
        case ADV_EV_END: printf("end\n"); return 0;
        case ADV_EV_ERROR: printf("runtime error %d: %s\n", (int)vm.err.line, vm.err.message); return 0;
        }
    }
    printf("too many events\n");
    return 0;
}
