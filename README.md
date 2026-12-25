<p align="center">
  <img src=".github/hero.png" alt="Capitalist Economy" width="100%">
</p>

# Capitalist Economy

Cargo pay by straight-line distance, weight, size and fragility.

Paid distance is the average of the road and the full straight line between pickup and drop-off (`RoadShare`, default 0.5), adjusted by real weight, size and fragility. `FlatPay` (default 1) removes the discount that pays each unit less the more you carry, for every cargo table, modded ones included.

Since Motor Town 0.7.21 the game saves waiting cargo with its price. The plugin recognises cargo it already priced, so a reload does not raise
it again, and puts cargo that had grown back to a normal price (`plugins/capitalist_pay.hpp`).

All income (every job, and what company drivers bring in) is multiplied by `[Pay] OverallMultiplier`, default 0.65; experience, sales, loans and refunds are not. It is read again while playing.

Tow prices follow the weight of the vehicle, trailer and cargo, the road distance, how far off the road it is and which way up it lies (`[Tow]`, `Enabled=0` for the game's own prices).

Slow routes are treated as off-road, going by the game's own route speed: between `RoadSpeed` (80 km/h) and `OffroadSpeed` (40 km/h) they lose the straight-line cut and gain up to `OffroadBonus` (1.5x). On a server this applies on the machine running the game.

Storage at every delivery point is multiplied at runtime (`[Storage] Multiplier`, default 10).

Economy console variables (company/bus/taxi profit share, patrol pay, depot use, town-status caps) are written in memory on whichever machine runs the world, and put back to the game's values elsewhere (`[Cvars]`).

NPC company work counts toward town status by the game's own rules (`[Town]`): an NPC bus at a stop raises that town's bus rate, an NPC taxi fare the drop-off town's taxi rate. The game recomputes bus every second from its residents, so the plugin patches that one store to keep the higher of the game's figure and the stored one (found by byte pattern; logged and skipped if a game update changes it) and drains NPC credit at `BusDecayPerSecond`. Garbage credit from stock deltas is in but unconfirmed in game.

Settings: `Binaries\Win64\plugins\capitalist_economy.ini`. On a dedicated server it must be installed on the server too.

## Install

Needs [Plugin Loader 1.2 or later](https://github.com/qxZap/mt-plugin-loader) (`version.dll`) in
`MotorTown\Binaries\Win64\`. Put `mt_plugin_CapitalistEconomy.dll` in `MotorTown\Binaries\Win64\plugins\`.

## Build

`build.bat` (MSVC 2022, x64) writes `out\mt_plugin_CapitalistEconomy.dll`.
