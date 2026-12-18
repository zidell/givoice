#include <gtk/gtk.h>
#include "portal.h"
#ifdef GIVOICE_KDE_ESCAPE_TEST
#include "input.h"
#endif
static Portal p;
static int record_presses, record_releases;
static int alt_presses, alt_releases;
static int stage, cancels, presses, releases, result=1;
static int submits, space_presses, space_releases;
static int bypass_spaces, enter_presses, enter_releases;
static GtkWidget *window;
static void event(const char *id, gboolean down, void *user) {
    (void)user;
    if (g_str_equal(id,"record")) { if(down) alt_presses++; else alt_releases++; }
    if (g_str_equal(id,"cancel") && down) { cancels++; portal_capture_escape(&p,FALSE); }
    if (g_str_equal(id,"submit") && down) { submits++; portal_capture_submit(&p,FALSE); }
}
static void record_signal(GDBusConnection *bus, const char *sender, const char *path,
                          const char *interface, const char *signal, GVariant *parameters, void *user) {
    (void)bus; (void)sender; (void)path; (void)interface; (void)signal; (void)user;
    gboolean down;
    g_variant_get(parameters, "(b)", &down);
    if (down) record_presses++; else record_releases++;
    portal_capture_escape(&p, down);
}
static gboolean received(GtkWidget *w, GdkEventKey *e, void *user) {
    (void)w;(void)user;
    if (e->keyval==GDK_KEY_Escape) {
        if(e->type==GDK_KEY_PRESS) presses++; else releases++;
    }
    if (e->keyval==GDK_KEY_space) {
        if(e->type==GDK_KEY_PRESS) space_presses++; else space_releases++;
    }
    if (e->keyval==GDK_KEY_Return || e->keyval==GDK_KEY_KP_Enter) {
        if(e->type==GDK_KEY_PRESS) enter_presses++; else enter_releases++;
    }
    return FALSE;
}
static gboolean key(guint symbol,gboolean down) {
    GError *error=NULL;
#ifdef GIVOICE_KDE_ESCAPE_TEST
    int code=input_keycode(symbol);
    if(code<0){g_printerr("No keycode for test key\n");gtk_main_quit();return FALSE;}
    symbol=code;
#endif
    GVariant *reply=g_dbus_connection_call_sync(p.bus,"com.videostew.givoice.Driver","/com/videostew/givoice/Driver","com.videostew.givoice.Driver","Key",g_variant_new("(ub)",symbol,down),NULL,0,1000,NULL,&error);
    if(!reply){g_printerr("inject: %s\n",error->message);g_clear_error(&error);gtk_main_quit();return FALSE;}
#ifdef GIVOICE_KDE_ESCAPE_TEST
    gboolean injected=FALSE;
    g_variant_get(reply,"(b)",&injected);
    if(!injected){g_printerr("Private test lost focus; injection stopped\n");gtk_main_quit();}
    g_variant_unref(reply);return injected;
#else
    g_variant_unref(reply);return TRUE;
#endif
}
#define CHECK(x) do {if(!(x)){g_printerr("FAIL stage=%d cancels=%d escape=%d/%d submits=%d space=%d/%d: %s\n",stage,cancels,presses,releases,submits,space_presses,space_releases,#x);gtk_main_quit();return G_SOURCE_REMOVE;}}while(0)
static gboolean tick(void *user) {
    (void)user;
    switch(stage) {
    case 0: CHECK(key(GDK_KEY_Shift_L,TRUE));CHECK(key(GDK_KEY_Shift_L,FALSE));break;
    case 1: CHECK(key(GDK_KEY_F12,TRUE));break;
    case 2: CHECK(record_presses==1); CHECK(key(GDK_KEY_Escape,TRUE));break;
    case 3: CHECK(cancels==1);CHECK(key(GDK_KEY_Escape,FALSE));CHECK(key(GDK_KEY_F12,FALSE));break;
    case 4: CHECK(record_releases==1); CHECK(presses==0 && releases==0);CHECK(key(GDK_KEY_Escape,TRUE));CHECK(key(GDK_KEY_Escape,FALSE));break;
    case 5: CHECK(presses==1 && releases==1);portal_capture_escape(&p,TRUE);break;
    case 6: CHECK(key(GDK_KEY_Escape,TRUE));break;
    case 7: CHECK(cancels==2);CHECK(key(GDK_KEY_Escape,FALSE));break;
    case 8: CHECK(presses==1 && releases==1);portal_capture_escape(&p,TRUE);break;
    case 9: CHECK(key(GDK_KEY_Control_L,TRUE));CHECK(key(GDK_KEY_Alt_L,TRUE));break;
    case 10: CHECK(key(GDK_KEY_Escape,TRUE));break;
    case 11: CHECK(cancels==3);CHECK(key(GDK_KEY_Escape,FALSE));break;
    case 12: CHECK(key(GDK_KEY_Alt_L,FALSE));CHECK(key(GDK_KEY_Control_L,FALSE));break;
#ifdef GIVOICE_KDE_ESCAPE_TEST
    case 13: p.preferred_trigger=g_strdup("Alt_R");p.native_shortcut=TRUE;
        g_dbus_connection_emit_signal(p.bus,NULL,"/com/videostew/givoice/Escape","com.videostew.givoice.Escape","TriggerChanged",g_variant_new("(s)","Alt_R"),NULL);break;
    case 14: CHECK(key(GDK_KEY_Alt_R,TRUE));break;
    case 15: CHECK(alt_presses==1);CHECK(key(GDK_KEY_Alt_R,FALSE));break;
    case 16: CHECK(alt_releases==1);portal_pause_shortcuts(&p);break;
    case 17: CHECK(key(GDK_KEY_Alt_R,TRUE));CHECK(key(GDK_KEY_Alt_R,FALSE));break;
    case 18: CHECK(alt_presses==1 && alt_releases==1);break;
#else
    case 13: stage=18;break;
#endif
    case 19: portal_capture_submit(&p,TRUE);break;
    case 20: CHECK(key(GDK_KEY_space,TRUE));break;
    case 21: CHECK(submits==1 && p.submit_down);CHECK(space_presses==0);CHECK(key(GDK_KEY_space,TRUE));break;
    case 22: CHECK(submits==1);CHECK(key(GDK_KEY_space,FALSE));break;
    case 23: CHECK(!p.submit_down);CHECK(space_presses==0 && space_releases==0);break;
    case 24: CHECK(key(GDK_KEY_space,TRUE));CHECK(key(GDK_KEY_space,FALSE));break;
    case 25: CHECK(space_presses==1 && space_releases==1);portal_capture_submit(&p,TRUE);break;
    case 26: CHECK(key(GDK_KEY_Shift_L,TRUE));CHECK(key(GDK_KEY_space,TRUE));break;
    case 27: CHECK(submits==1 && space_presses>=2);CHECK(key(GDK_KEY_space,FALSE));CHECK(key(GDK_KEY_Shift_L,FALSE));break;
    case 28: CHECK(space_presses==space_releases);bypass_spaces=space_presses;break;
    case 29: CHECK(key(GDK_KEY_space,TRUE));break;
    case 30: CHECK(submits==2 && p.submit_down);CHECK(key(GDK_KEY_space,FALSE));break;
    case 31: CHECK(!p.submit_down);CHECK(space_presses==bypass_spaces && space_releases==bypass_spaces);break;
    case 32: CHECK(key(GDK_KEY_space,TRUE));CHECK(key(GDK_KEY_space,FALSE));break;
    case 33: CHECK(space_presses==bypass_spaces+1 && space_releases==bypass_spaces+1);break;
    case 34: portal_capture_submit(&p,TRUE);break;
    case 35: CHECK(key(GDK_KEY_Return,TRUE));CHECK(key(GDK_KEY_Return,FALSE));break;
    case 36: CHECK(key(GDK_KEY_KP_Enter,TRUE));CHECK(key(GDK_KEY_KP_Enter,FALSE));break;
    case 37: CHECK(submits==2 && enter_presses==2 && enter_releases==2);
        bypass_spaces=space_presses;
        CHECK(key(GDK_KEY_a,TRUE));CHECK(key(GDK_KEY_a,FALSE));break;
    // 150 ms ticks: the second space is >1s after the letter, <1s after the first space.
    case 41: case 45: case 47:
        CHECK(key(GDK_KEY_space,TRUE));CHECK(key(GDK_KEY_space,FALSE));break;
    case 46: CHECK(submits==2 && space_presses==bypass_spaces+2 && space_releases==space_presses);
        CHECK(key(GDK_KEY_BackSpace,TRUE));CHECK(key(GDK_KEY_BackSpace,FALSE));break;
    case 48: CHECK(submits==2 && space_presses==bypass_spaces+3 && space_releases==space_presses);break;
    // The earlier typing interval has expired. Tab alone must start a new one.
    case 55: CHECK(key(GDK_KEY_Tab,TRUE));CHECK(key(GDK_KEY_Tab,FALSE));break;
    case 56: CHECK(key(GDK_KEY_space,TRUE));CHECK(key(GDK_KEY_space,FALSE));break;
    case 57: CHECK(submits==2 && space_presses==bypass_spaces+4 && space_releases==space_presses);break;
    case 58: case 59: case 60: case 61: case 62: case 63: break;
    case 64: CHECK(key(GDK_KEY_space,TRUE));break;
    case 65: CHECK(submits==3 && p.submit_down);CHECK(key(GDK_KEY_space,FALSE));break;
    case 66: CHECK(!p.submit_down && space_presses==bypass_spaces+4 && space_releases==space_presses);break;
    case 38: case 39: case 40: case 42: case 43: case 44:
    case 49: case 50: case 51: case 52: case 53: case 54: break;
    default: CHECK(presses==1 && releases==1);result=0;g_print("PASS: real desktop: hold/toggle/modifier Escape, Tab then Space delivered, Space submit after typing pause, repeats/releases swallowed, Shift+Space/idle Space/Enter/KP_Enter delivered\n");gtk_main_quit();return G_SOURCE_REMOVE;
    }
    stage++;return G_SOURCE_CONTINUE;
}
int main(int argc,char **argv) {
    gtk_init(&argc,&argv);
    GError *error=NULL;
    if(!portal_init(&p,event,NULL,&error)){g_printerr("init %s\n",error->message);return 1;}
    guint own=g_bus_own_name_on_connection(p.bus,"com.videostew.givoice",0,NULL,NULL,NULL,NULL);
    g_dbus_connection_signal_subscribe(p.bus, "com.videostew.givoice.Driver",
        "com.videostew.givoice.Driver", "Record", "/com/videostew/givoice/Driver",
        NULL, 0, record_signal, NULL, NULL);
    window=gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window),"Private Escape test");
    gtk_container_add(GTK_CONTAINER(window),gtk_entry_new());
    g_signal_connect(window,"key-press-event",G_CALLBACK(received),NULL);
    g_signal_connect(window,"key-release-event",G_CALLBACK(received),NULL);
    gtk_widget_show_all(window);gtk_window_present(GTK_WINDOW(window));
    g_timeout_add(150,tick,NULL);gtk_main();
    portal_clear(&p);g_bus_unown_name(own);return result;
}
