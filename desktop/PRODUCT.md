# Product

<!-- impeccable:product-schema 1 -->

Written from the approved brief, the README and the code. Nobody was interviewed for this file; lines marked (inferred) need a check by the project owners.

## Platform

web

## Users

BMW and MINI owners with an EntryNav2 head unit. Many are not technical. They sit in a parked car with a laptop and an ENET cable, by day or at night, often without internet. The job: put CarPlay on the head unit, keep it up to date, or find out why something does not work. Turkish and English speakers.

Second group (inferred): people who code cars for others and use the app more often.

## Product Purpose

"EntryNav2 CarPlay Installer" is a desktop app for Windows, macOS and Linux. It does over the cable what the README describes as SSH commands: find the head unit, check compatibility, install, update, remove, restart and collect logs. Success means that a person without terminal knowledge ends with a working head unit, and always knows whether it is safe to touch the cable or the ignition.

## Positioning

The change on the head unit runs there as one job. It finishes, or puts the old version back, even when the cable is pulled out.

## Operating Context

- The app is a Wails window with a web view, 1040x760 at first, never smaller than 820x600.
- The user downloads at home and installs in the car.
- A restart leaves the screen black for about three minutes. That is normal, and must be said before it happens.

## Capabilities and Constraints

- Plain HTML, CSS and JavaScript. No build step, no packages, no external resources, strict CSP.
- Compatibility check first; a blocking result stops the installation.
- Installing and removing need two ticked statements: parked in P with ignition on; stable power and the cable stays plugged in.
- From the backup step on, the work in the car cannot be cancelled.
- A restart is always its own decision.
- The app never turns SSH on, never stores the password and asks before it trusts a changed host key.
- Release notes, device output and errors are untrusted text. Links open only inside the project on GitHub.
- Terms. English: head unit, ignition, test version, logs. Turkish: araç ünitesi (short: ünite), kontak, deneme sürümü, kayıtlar.

## Brand Commitments

The name is fixed. No BMW, MINI or Apple logos and no imitation of their interfaces. The voice is plain, short and calm, with correct Turkish.

## Evidence on Hand

Screenshots of CarPlay in a car are in `../docs/images/`. There are no user numbers or testimonials; do not invent any.

## Product Principles

1. Say what is happening in the car, and what the user must not touch.
2. One next step per screen.
3. An error names the cause and the way out. The raw text is always reachable.
4. Offline is a normal situation, not a failure.
5. Never promise more than the head unit has reported.

## Accessibility & Inclusion

Complete keyboard use, visible focus, live announcements, text contrast of at least 4.5:1 in both themes, reduced motion respected. No state is shown by color alone.
