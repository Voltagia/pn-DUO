package dev.peanuts.companion;

import android.app.Presentation;
import android.content.Context;
import android.os.Bundle;
import android.view.Display;

import dev.peanuts.screens.Screens;

/** The companion page (CompanionPage) on the second display, owned by the game's activity */
final class CompanionPresentation extends Presentation {
    private final CompanionPage page;

    CompanionPresentation(Context outer, Display display, String gameName) {
        super(outer, display);
        page = new CompanionPage(getContext(), getWindow(), gameName);
        page.secondScreen(Screens.ownScreen(outer, display));   // Companion ratio applies on the device's own second screen, not on a TV
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        setContentView(page.create());
    }

    @Override protected void onStart() { super.onStart(); page.start(); }
    @Override protected void onStop() { page.stop(); super.onStop(); }
}
