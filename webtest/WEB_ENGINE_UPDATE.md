# MerdenBrowser — Web compatibility update 0.1

This update keeps MerdenOS's native freestanding C web engine. It does not require Chromium, WebKit, libc or an external JavaScript VM.

## Changes
- Responsive CSS: viewport dimensions from browser window, width/height media queries (min/max/exact), screen/all, orientation, basic light and motion preferences. Re-cascade on viewport changes.
- CSS custom properties cascade locally and inherit through the DOM rather than leaking across siblings. Basic var() fallback and nested substitutions.
- Basic CSS math: calc() addition/subtraction, min(), max(), clamp() when operands have compatible units. Viewport units, including approximate dvh/svh/lvh.
- General sibling selector, attribute word and dash matches, multiple supported pseudo-class states and nth-child(An+B), hidden attribute. Unsupported selectors are not treated as universal matches.
- Flex grow/shrink and basis (horizontal layout), row/column gap, fractional grow factors, space-evenly.
- A dedicated 4 MiB resettable CSS arena and per-node external stylesheet source caching; repeated styling no longer permanently allocates the rules in the DOM arena.
- Basic Promise constructor, then/catch/finally, resolve/reject/all/race, microtask queue with bounded work; Promise.all/race accept array-like values with forEach.
- Distinct DOMContentLoaded and load events, readyState, currentTarget, defaultPrevented, removal of event listeners; basic matchMedia(), getComputedStyle() snapshot, style.setProperty/getPropertyValue/removeProperty, negative array/string .at(), cancelAnimationFrame.
- JS arena attempts 8 MiB and falls back to 2 MiB; external script buffer up to 512 KiB, external CSS buffer up to 256 KiB. These are bounded compatibility limits, not unbounded allocation.
- DOM cycle guard and pointer-aligned arenas.
- Initial layout before script execution so viewport-dependent style queries have a layout to inspect.

## Testing
On a Linux development host with GCC:
```sh
sh webtest/compat.sh
sh webtest/build.sh
./webtest/webtest webtest/modern.html 500 10
```
The regression fixture asserts responsive resizing, math, inherited variables, CSS matching, Flexbox, Promise ordering/rejection/all, DOM events and 100 repeated CSS cascades. It also checks that one external stylesheet is requested only once. The six browser C files were compiled using the project's 32-bit freestanding flags.

For a full OS build use the existing Makefile and the normal MerdenOS build dependencies (GRUB, assembler, etc.). Rebuild rather than reusing old .o files or ISO images. No bootable image is included in this source update.

## Known limits
This is an incremental compatibility upgrade, **not a full browser standard implementation**. Promise and DOM support are partial, no general garbage collector, no complete CSS grid/flex algorithm, no full CSS math with mixed percentage/length operands, no complete selector grammar, no live MediaQueryList, no complete computed-style object, no native ES modules, no async/await, no complete fetch/WebSocket/IndexedDB/WebCrypto/Service Worker or browser sandbox. JS still uses CP1251-oriented text handling. Current host fetch returns bytes, not complete response/security metadata; a standards-compliant Fetch API needs network changes. The browser is not suitable for entering real account credentials until isolation and security are properly implemented and audited.

Google and Telegram Web were not verified against a booted OS; use the regression suite, then real-site diagnostics to decide the next phase. Real Telegram Web login and messaging are not expected to work yet.
