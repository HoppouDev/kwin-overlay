Folder for storing external protocols that aren't in released wayland-protocols or Plasma specific.

## xx-window-overlay-v1

Experimental. Lets a client attach surfaces on top of another client's window
(HUDs, frame-rate counters, in-game menus). KWin only exposes the global when
`KWIN_WAYLAND_SUPPORT_XX_WINDOW_OVERLAY_V1=1` is set, and never to sandboxed
clients.

Security: with the variable set, any unsandboxed client can create an overlay
with keyboard area `all` and propagation `pass`, and then receives every key
sent to the target window while it is active. Overlays cannot target the lock
screen, input method windows or popups, receive nothing while the screen is
locked, and cannot take pointer or touch input outside the target window.
