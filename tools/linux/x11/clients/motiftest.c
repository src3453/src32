/*
 * motiftest: a Motif window (MainWindow, Label, PushButton, ToggleButton) as a smoke test of
 * Xt + Xm on Xsgc. It creates the widgets, maps them, lets the server draw for SECONDS (default 3,
 * argv[1]) and prints the size of the shell; "motiftest: ok" means Xm came up and the button works:
 * the program presses it itself with XTestFakeButtonEvent-less means (XtCallCallbacks).
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <Xm/Xm.h>
#include <Xm/MainW.h>
#include <Xm/RowColumn.h>
#include <Xm/Label.h>
#include <Xm/PushB.h>
#include <Xm/ToggleB.h>

static int clicks;

static void clicked(Widget w, XtPointer c, XtPointer d) { clicks++; }

int main(int argc, char **argv)
{
    XtAppContext app;
    Widget top, main_w, row, label, button, toggle;
    Arg args[8];
    XmString s;
    Dimension w, h;
    int n, secs = argc > 1 ? atoi(argv[1]) : 3, i;

    top = XtVaAppInitialize(&app, "Motiftest", NULL, 0, &argc, argv, NULL, NULL);
    main_w = XmCreateMainWindow(top, "main", NULL, 0);
    n = 0;
    XtSetArg(args[n], XmNorientation, XmVERTICAL); n++;
    row = XmCreateRowColumn(main_w, "row", args, n);
    s = XmStringCreateLocalized("Hello, Motif on the SGC");
    n = 0; XtSetArg(args[n], XmNlabelString, s); n++;
    label = XmCreateLabel(row, "label", args, n);
    XmStringFree(s);
    s = XmStringCreateLocalized("Push me");
    n = 0; XtSetArg(args[n], XmNlabelString, s); n++;
    button = XmCreatePushButton(row, "button", args, n);
    XmStringFree(s);
    XtAddCallback(button, XmNactivateCallback, clicked, NULL);
    s = XmStringCreateLocalized("Toggle");
    n = 0; XtSetArg(args[n], XmNlabelString, s); n++;
    toggle = XmCreateToggleButton(row, "toggle", args, n);
    XmStringFree(s);
    XtManageChild(label); XtManageChild(button); XtManageChild(toggle);
    XtManageChild(row);
    XtManageChild(main_w);
    XtRealizeWidget(top);

    for (i = 0; i < secs * 10; i++) {          /* process events for a while */
        while (XtAppPending(app))
            XtAppProcessEvent(app, XtIMAll);
        usleep(100000);
    }
    XtVaGetValues(top, XmNwidth, &w, XmNheight, &h, NULL);
    printf("motiftest: shell %dx%d\n", (int)w, (int)h);
    XtCallCallbacks(button, XmNactivateCallback, NULL);
    if (w < 40 || h < 40 || clicks != 1) {
        printf("motiftest: FAIL (clicks=%d)\n", clicks);
        return 1;
    }
    printf("motiftest: ok\n");
    return 0;
}
