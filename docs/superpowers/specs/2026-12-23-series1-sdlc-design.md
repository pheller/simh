# Series/1: SDLC communications attachment (step 5b) - design

Approved in conversation. First of four steps towards SNA: (1) this card, (2) EDX SNA
5719-XX9 against a small test host, (3) two Series/1s with APPC, (4) a mainframe.

## Intent
Run IBM's SNA software. All of it needs this card.

## Approaches to the line
1. **TCP between simulators, one message per frame (chosen).** Works anywhere, and
   each end can be tested alone.
2. Bit-level SDLC on real serial hardware. Needs special adapters.
3. An existing emulator's protocol. Would tie the card to one partner; a converter can
   be added when a mainframe is tried.

## Design
- `series1_sdlc.c`, device `SDLC`, address 0A, ID 1016, disabled by default.
- Everything in GA34-0245-0 chapter 2 that a program can see on a leased line:
  primary and secondary stations, chaining, suppress exception, both timers, status
  words, DCB checks and the diagnostic commands.
- `ATTACH SDLC <port>` waits, `ATTACH SDLC <host>:<port>` connects.
- `WRAP`, `FRAME=` and `SHOW FRAME` let scripts test the card without a partner.

## Non-goals
Dial-up, multipoint, real serial hardware, the indicator panel.

## Done when
A test tier with values from the manual passes; IBM's diagnostic for the card passes;
two simulators exchange frames; existing tests, diagnostics and EDX still pass.
