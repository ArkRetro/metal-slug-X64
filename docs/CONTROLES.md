# Mando de la N64

Correspondencia del mando de la N64 con el de la Neo Geo en el juego
(`src/actor.c`, `src/gameplay.c` `msx_game_mount_pad`).

| N64 | Neo Geo | En el juego |
| --- | --- | --- |
| Cruceta o stick | palanca | mover, apuntar arriba, agacharse |
| B | A | disparar |
| A | B | saltar |
| R | C | granada (también en la pausa: bit `0x40` de la palabra de mando) |
| START | SELECT / START | pausa durante el juego; START en la continuación |
| C-arriba | A+B | montado: salir del vehículo con ataque (bit 7 de `0CA1B8`) |
| C-abajo | abajo + B | montado: salir del vehículo sin ataque |
| Z | — | sin uso en el juego (menús: barra de vida, combo de pruebas) |
| L | — | sin uso en el juego (cartuchos de referencia: diagnóstico) |

- **R ya no reinicia la partida.** El reinicio por R (añadido del port) se ha
  quitado; tras el combo del menú de pruebas (L+R / Z+R) la R que sigue
  pulsada no lanza granada hasta soltarla.
- **Z queda sin uso en el juego** para no duplicar la granada. Sigue
  sirviendo en los menús: la barra de vida opcional (`src/main.c`) y el combo
  R+L / R+Z del menú de pruebas (`mselect_combo`, solo de pruebas).
- **A+B montado no sale.** En el original A+B juntos forman el bit 7 de la
  palabra de mando (`neo_vslot_route`, máscara `0x30` de la tabla `0CA1B0`),
  que es la salida con ataque. Mientras el jugador va montado (`0C309C`) el
  port quita el bit 7 de A+B (quedan los bits 4 y 5) y solo C-arriba lo
  produce: mantiene A y B como el A+B del original (bit 7 nuevo en su primera
  actualización). A pie A+B es el del original y C-arriba / C-abajo no
  añaden nada.
- **C-abajo** mantiene abajo y pulsa B cuando la rama de salida sin ataque
  del vehículo la toma (`exit_ready`; se suelta entre pulsaciones para que B
  sea nueva). Por vehículo (desensamblado de la ROM, todo ya traducido):

| Vehículo (tipo `+21`) | Salida sin ataque (`0AA7FC` tipo 1) | `exit_ready` | Captura MAME |
| --- | --- | --- | --- |
| SV-001 `092A32` y su copia `093C9A` de la M3 (1) | agachado `09315E`/`09321A`, B → `0937C6` → `0937E4` (salto fuera; tipo 1 al final del programa `292200`) | estado `09315E`/`09321A` en el suelo | `tankjump` (10627: `092DDA → 093138 → 09315E → 0937C6`) y `tankcrouch` |
| Camel Slug `03458E` (2) | `03517C`: abajo + B nueva en el suelo, en todos los estados montados | `+15` bit 6 | ninguna (las familias `slug*` no lo tienen): **pendiente** de captura |
| Slugnoid `09692C` (3) | `096708` en `096E02`: `+84` y fin del programa de agacharse (`00427A`); B antes salta (`096F86`) | `096E02`, `+84`, en el suelo, último cuadro del programa (espera 1 y fin `004352`) | `slugp0..3` |
| Vehículo `0AC866` de la M3 (4) | `0AE260`: `+99` (aterrizado con abajo, `0ACD8C`) y abajo + B | `+99` | `m3veh2` (137930: `0ACD96 → 0AC870`) |
| Manivela `095C98` de la M5 (5) | `095C76`: cualquier entrada salvo A suelta (tipo 3/5) | abajo basta: no se pulsa B | `m5grab` |

  `tools/test_neo_family.c` comprueba en las familias que, en los estados
  sondeados, abajo + B nueva sale exactamente cuando `exit_ready` lo decía;
  `tools/test_vehicle_pad.c` (`make check-core`) comprueba las palabras de
  mando (A+B montado, C-arriba, C-abajo, a pie).
- El SV-001 también sale desde la marcha o la parada si abajo y B llegan
  juntos (`092DDA/092F94 → 093138 → 0937C6` en una actualización); C-abajo
  espera al agachado y sale una actualización después.
- ares: C-arriba / C-abajo son `R-Up` / `R-Down` del `VirtualPad1`
  (`tools/ares_private_data.py` les pone las teclas u / j en la copia privada);
  la granada es R (`R-Bumper`, tecla e).

## Pruebas

- `make check-core`: `tools/test_vehicle_pad.c`.
- Familias (`make check`): las de vehículos iguales bit a bit (`tank*`,
  `slug*`, `slugp0..3`, `m3tank*`, `m3veh*`, `m5sewer*`, `m5grab`); la
  comprobación de `exit_ready` se cumple en `slugtour`, `slugp0..3` y `m3veh2`.
- ares (`tools/test_pad_remap_ares.py`, M5 E3, 75 s): R lanza granada y no
  reinicia; la manivela `095C98` (tipo 5) se suelta con C-abajo y con
  C-arriba (`MSX player left vehicle kind=3`). PASS.
- **Pendiente**: la salida abajo + B de la Camel Slug (`03517C`, tipo 1) no
  está en ninguna captura de MAME (traducida, sin familia que la pase); y en
  ares, montar un Slug (SV-001, Camel, Slugnoid) en 75 s con el mando ciego
  no es posible (están a cientos de cámaras del inicio del menú): A+B
  montado, C-abajo y C-arriba sobre ellos están probados en las familias y
  en `test_vehicle_pad`, no en ares.

La EEPROM (`src/msx_options.c`) no guarda botones: no cambia.
