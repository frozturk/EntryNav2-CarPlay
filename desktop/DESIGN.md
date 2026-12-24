---
name: EntryNav2 CarPlay Installer
description: Calm, one-step-at-a-time desktop installer with a live drawing of the cable between laptop and car.
colors:
  ground: "#ffffff"
  ground-dark: "#151b1f"
  ink: "#17222a"
  ink-dark: "#e9eff1"
  soft: "#52626c"
  soft-dark: "#a9b7be"
  line: "#d5dce0"
  line-dark: "#313c43"
  field: "#ffffff"
  field-dark: "#1c2429"
  field-line: "#768691"
  field-line-dark: "#788892"
  code: "#f0f4f5"
  code-dark: "#0f1417"
  petrol: "#0e5a70"
  petrol-dark: "#7ccbdd"
  petrol-over: "#0a4557"
  petrol-over-dark: "#a3dcea"
  on-petrol: "#ffffff"
  on-petrol-dark: "#0b1d24"
  rail: "#0e4252"
  rail-dark: "#0b2f3b"
  rail-current: "#1f6072"
  rail-current-dark: "#1a4c5c"
  rail-ink: "#f2f8f9"
  rail-soft: "#b4cdd4"
  cable-yellow: "#f5be1a"
  ok: "#17693f"
  ok-dark: "#7fd3a1"
  warn: "#874a00"
  warn-dark: "#f0be60"
  stop: "#b3261e"
  stop-dark: "#ffa79e"
typography:
  headline:
    fontFamily: "system-ui, -apple-system, Segoe UI, Roboto, Noto Sans, sans-serif"
    fontSize: "1.625rem"
    fontWeight: 650
    lineHeight: 1.25
    letterSpacing: "-0.01em"
  title:
    fontFamily: "system-ui, -apple-system, Segoe UI, Roboto, Noto Sans, sans-serif"
    fontSize: "1.125rem"
    fontWeight: 650
    lineHeight: 1.35
  body:
    fontFamily: "system-ui, -apple-system, Segoe UI, Roboto, Noto Sans, sans-serif"
    fontSize: "0.9375rem"
    fontWeight: 400
    lineHeight: 1.5
  label:
    fontFamily: "system-ui, -apple-system, Segoe UI, Roboto, Noto Sans, sans-serif"
    fontSize: "0.8125rem"
    fontWeight: 400
    lineHeight: 1.5
  mono:
    fontFamily: "ui-monospace, SF Mono, Consolas, DejaVu Sans Mono, monospace"
    fontSize: "0.78rem"
    lineHeight: 1.55
rounded:
  code: "4px"
  control: "6px"
  dialog: "10px"
spacing:
  xs: "4px"
  sm: "8px"
  md: "16px"
  lg: "28px"
  edge: "40px"
components:
  button-primary:
    backgroundColor: "{colors.petrol}"
    textColor: "{colors.on-petrol}"
    rounded: "{rounded.control}"
    padding: "6px 16px"
  button-primary-hover:
    backgroundColor: "{colors.petrol-over}"
  button-default:
    backgroundColor: "{colors.field}"
    textColor: "{colors.ink}"
    rounded: "{rounded.control}"
    padding: "6px 16px"
  button-danger:
    backgroundColor: "{colors.stop}"
    textColor: "#ffffff"
    rounded: "{rounded.control}"
    padding: "6px 16px"
  input:
    backgroundColor: "{colors.field}"
    textColor: "{colors.ink}"
    rounded: "{rounded.control}"
    padding: "5px 12px"
  rail-item-current:
    backgroundColor: "{colors.rail-current}"
    textColor: "{colors.rail-ink}"
    rounded: "{rounded.control}"
    padding: "6px 8px"
---

# Design System: EntryNav2 CarPlay Installer

The values above are copied from `frontend/dist/style.css`. When they differ, the CSS is right. The `-dark` values apply when the system uses a dark theme.

## Overview

**Creative North Star: "The Cable on the Seat"**

The user sits in a parked car with a laptop and a yellow ENET cable. The app shows that same scene: laptop, cable, head unit. Everything else is a quiet page that says what is happening and what to do next.

**Key characteristics:**
- The drawing in the rail shows the state of the connection on every screen.
- The heading of a screen is the current state ("Wrong password"), not a category.
- One next step per screen. Other actions look weaker.
- Text on a plain ground. Space and thin lines make the groups.

## Colors

Petrol for structure and actions, neutral greys with a slight petrol tint, one yellow.

- **Petrol**: rail, primary button, links, current step.
- **Cable yellow**: the cable and its plug.
- **Ok, warn, stop**: results, warnings, errors.

**The Yellow Cable Rule.** Yellow is only for the cable. It never marks a button, a warning or a heading.

**The Say It Twice Rule.** A state is never shown by color alone. There is always a word, and usually an icon.

## Typography

One family, the font of the system, because the app must load nothing. Four sizes in `rem`: 13, 15, 18 and 26 px. Two weights: 400 and 650. Text lines end at 68 characters. Monospace is only for paths, fingerprints and output of the device. Numbers that change use tabular figures.

## Layout

A rail of 224 px and one column of at most 760 px. The column has one left edge, 40 px from the rail. Forms are at most 480 px wide. The window opens at 1040x760 and is never smaller than 820x600; only the column scrolls.

The order is always: heading, one sentence, content, actions, extra information. A running operation takes over the screen it was started from. Other screens then show one strip above the column.

## Elevation & Depth

The app is flat. Lines and a slightly darker ground separate things. Only the dialog has a shadow (`0 16px 48px rgba(0, 0, 0, 0.35)`), because it is the only thing that lies above the page.

## Shapes

Controls have a radius of 6 px, output blocks 4 px, the dialog 10 px. Icons share a 24 px grid, one line width and round ends. Warning is a triangle, stop is an octagon, ok is a circle, so they also differ without color.

## Components

- **Buttons**: at least 36 px high. Primary is filled petrol, default has a border, quiet is only text. An action that changes or deletes something in the car opens a dialog first, and its label ends with "…" when it is not a step of a list.
- **Disabled buttons**: stay reachable by keyboard and do nothing. The reason stands next to them.
- **Inputs**: label above, hint below. An error replaces the hint and the border turns red.
- **Steps**: tick for done, filled dot for running, cross for failed, empty dot for waiting. Only the running step has a bar.
- **Dialog**: a question as heading, what will happen, the statements to tick, then Cancel and the action. The action keeps its own name ("Remove CarPlay"), never "OK".
- **Message**: icon and text, no box.
- **Wiring drawing**: the plug sits in the head unit when a unit answers. A lock means that it does not let us in. Tiles light up when connected. A dashed frame means that it does not answer or is restarting.

**Motion.** The plug moves in 260 ms. Dots run along the cable only while the app searches or connects. Buttons shrink to 98% while pressed. The dialog fades in within 180 ms. Screens change without animation, because people switch between them often. With reduced motion nothing travels.

## Do's and Don'ts

### Do:
- **Do** write the state as the heading and the way out below it.
- **Do** keep exactly one primary button, or none, on a screen.
- **Do** check every text in Turkish and English at 820 px.
- **Do** keep raw output reachable under "Technical details".

### Don't:
- **Don't** use logos, or imitate the look, of BMW, MINI or Apple.
- **Don't** add gradients, glow, emoji, cards in cards or decorative badges.
- **Don't** use yellow outside the cable.
- **Don't** animate anything that only decorates.
- **Don't** load fonts, scripts or images from outside; the CSP blocks them.
