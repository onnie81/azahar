# Thor performance: master, RF and thor-master-gt

Mean frame time in ms, lower is faster. 61 of 61 states measured, last result 2026-12-16 04:16 UTC.

| Build | Commit |
|---|---|
| master | 6d60f10, plus the two fixes it needs to run these states: loading save states from before the HLE DSP changes, and defining medp in Vulkan fragment shaders (#2890 crash) |
| RF | b36570a |
| thor-master-gt | 2c1570e (release thor-gt-2c1570e) |

Thor, Turnip v27.0.0-R3. Each state is loaded from a save state and run for 450 frames; the mean is over frames 61 to 450 and over 3 runs. The emulated clock is fixed and the cores run on CPUs 3 to 7. The harness sets nothing else, so every build runs at its own default settings. thor-master-gt is measured with the GPU thread off and one frame ahead.

## Against master

| Build | States | Median speed | Faster by 2% or more | Slower by 2% or more |
|---|---|---|---|---|
| RF | 59 | 1.76x | 50 | 9 |
| thor-master-gt, GPU thread off | 61 | 1.22x | 61 | 0 |
| thor-master-gt, one frame ahead | 61 | 1.59x | 61 | 0 |

## Against RF

| Build | States | Median speed | Faster by 2% or more | Slower by 2% or more |
|---|---|---|---|---|
| thor-master-gt, GPU thread off | 59 | 0.90x | 17 | 40 |
| thor-master-gt, one frame ahead | 59 | 1.02x | 31 | 24 |

Crashed states: master 0, RF 2, thor-master-gt off 0, thor-master-gt one ahead 0.

## By state

| Game | Frame | master | RF | gt off | gt 1 ahead | RF pictures | gt off pictures | gt 1 ahead pictures |
|---|---:|---:|---:|---:|---:|---|---|---|
| Adventure Time: Finn Jake Investigations | 7200 | 4.99 | 4.69 | 2.84 | 2.43 | [11.04% of pixels, 19.8 dB](thor-performance/adventure-time-finn-jake-investigations-7200.webp) | [6.87% of pixels, 57.9 dB](thor-performance/adventure-time-finn-jake-investigations-7200.webp) | [8.02% of pixels, 39.8 dB](thor-performance/adventure-time-finn-jake-investigations-7200.webp) |
| Batman: Arkham Origins Blackgate | 5100 | 7.95 | 28.02 | 1.96 | 1.41 | [50.56% of pixels, 22.4 dB](thor-performance/batman-arkham-origins-blackgate-5100.webp) | [10.00% of pixels, 57.1 dB](thor-performance/batman-arkham-origins-blackgate-5100.webp) | [28.33% of pixels, 30.8 dB](thor-performance/batman-arkham-origins-blackgate-5100.webp) |
| Ben 10: Omniverse | 6000 | 4.54 | 6.17 | 3.87 | 2.07 | [0.01% of pixels, 44.3 dB](thor-performance/ben-10-omniverse-6000.webp) | [0.09% of pixels, 83.5 dB](thor-performance/ben-10-omniverse-6000.webp) | [0.09% of pixels, 45.1 dB](thor-performance/ben-10-omniverse-6000.webp) |
| Ben 10: Omniverse 2 | 7200 | 3.53 | 5.15 | 3.14 | 1.50 | [33.09% of pixels, 17.9 dB](thor-performance/ben-10-omniverse-2-7200.webp) | [11.14% of pixels, 55.2 dB](thor-performance/ben-10-omniverse-2-7200.webp) | [18.54% of pixels, 23.8 dB](thor-performance/ben-10-omniverse-2-7200.webp) |
| Big Hero 6: Battle in the Bay | 5400 | 5.53 | 7.03 | 4.96 | 1.16 | [43.48% of pixels, 29.7 dB](thor-performance/big-hero-6-battle-in-the-bay-5400.webp) | [47.95% of pixels, 51.6 dB](thor-performance/big-hero-6-battle-in-the-bay-5400.webp) | [48.24% of pixels, 38.0 dB](thor-performance/big-hero-6-battle-in-the-bay-5400.webp) |
| Bravely Default | 4500 | 4.28 | 4.77 | 4.07 | 2.97 | same | [9.58% of pixels, 62.5 dB](thor-performance/bravely-default-4500.webp) | [9.58% of pixels, 62.5 dB](thor-performance/bravely-default-4500.webp) |
| Captain America: Super Soldier | 6900 | 6.06 | 1.23 | 5.46 | 4.86 | [29.19% of pixels, 39.3 dB](thor-performance/captain-america-super-soldier-6900.webp) | [14.73% of pixels, 55.4 dB](thor-performance/captain-america-super-soldier-6900.webp) | [26.04% of pixels, 42.2 dB](thor-performance/captain-america-super-soldier-6900.webp) |
| Castlevania: Lords of Shadow: Mirror of Fate | 4800 | 10.47 | 3.30 | 8.81 | 7.25 | [69.70% of pixels, 17.6 dB](thor-performance/castlevania-lords-of-shadow-mirror-of-fate-4800.webp) | [89.75% of pixels, 16.6 dB](thor-performance/castlevania-lords-of-shadow-mirror-of-fate-4800.webp) | [89.75% of pixels, 16.5 dB](thor-performance/castlevania-lords-of-shadow-mirror-of-fate-4800.webp) |
| Classic Games Overload: Card Puzzle Edition | 900 | 3.20 | 4.21 | 2.82 | 2.19 | [29.68% of pixels, 31.8 dB](thor-performance/classic-games-overload-card-puzzle-edition-900.webp) | [6.79% of pixels, 63.8 dB](thor-performance/classic-games-overload-card-puzzle-edition-900.webp) | [7.29% of pixels, 40.2 dB](thor-performance/classic-games-overload-card-puzzle-edition-900.webp) |
| Disney Magical World 2 | 600 | 4.91 | 3.70 | 4.02 | 3.77 | [68.00% of pixels, 10.4 dB](thor-performance/disney-magical-world-2-600.webp) | [0.27% of pixels, 78.6 dB](thor-performance/disney-magical-world-2-600.webp) | [41.61% of pixels, 42.4 dB](thor-performance/disney-magical-world-2-600.webp) |
| Driver: Renegade | 5100 | 2.78 | 2.55 | 2.68 | 2.08 | [24.33% of pixels, 35.4 dB](thor-performance/driver-renegade-5100.webp) | [7.97% of pixels, 60.9 dB](thor-performance/driver-renegade-5100.webp) | [13.34% of pixels, 46.8 dB](thor-performance/driver-renegade-5100.webp) |
| FIFA Soccer 13 | 6900 | 2.69 | 1.31 | 2.47 | 2.14 | [52.20% of pixels, 18.3 dB](thor-performance/fifa-soccer-13-6900.webp) | [12.75% of pixels, 58.9 dB](thor-performance/fifa-soccer-13-6900.webp) | [48.06% of pixels, 22.8 dB](thor-performance/fifa-soccer-13-6900.webp) |
| Finding Nemo: Escape to the Big Blue: Special Edition | 600 | 5.17 | 2.62 | 3.70 | 3.37 | same | [0.0026% of pixels, 98.0 dB](thor-performance/finding-nemo-escape-to-the-big-blue-special-edition-600.webp) | [1.20% of pixels, 64.2 dB](thor-performance/finding-nemo-escape-to-the-big-blue-special-edition-600.webp) |
| Fire Emblem Echoes: Shadows of Valentia | 7200 | 7.64 | 1.59 | 1.65 | 1.47 | [11.85% of pixels, 60.8 dB](thor-performance/fire-emblem-echoes-shadows-of-valentia-7200.webp) | [30.54% of pixels, 56.3 dB](thor-performance/fire-emblem-echoes-shadows-of-valentia-7200.webp) | [44.27% of pixels, 37.5 dB](thor-performance/fire-emblem-echoes-shadows-of-valentia-7200.webp) |
| Fire Emblem Fates: Special Edition | 1800 | 5.43 | 1.18 | 1.27 | 0.88 | [25.35% of pixels, 23.7 dB](thor-performance/fire-emblem-fates-special-edition-1800.webp) | [6.43% of pixels, 35.6 dB](thor-performance/fire-emblem-fates-special-edition-1800.webp) | [9.64% of pixels, 29.9 dB](thor-performance/fire-emblem-fates-special-edition-1800.webp) |
| Frogger 3D | 6000 | 5.01 | 3.62 | 3.66 | 3.49 | [11.20% of pixels, 36.3 dB](thor-performance/frogger-3d-6000.webp) | [9.04% of pixels, 59.4 dB](thor-performance/frogger-3d-6000.webp) | [14.07% of pixels, 32.6 dB](thor-performance/frogger-3d-6000.webp) |
| Frozen: Olaf's Quest | 6600 | 4.20 | 5.87 | 3.89 | 1.81 | [41.59% of pixels, 23.2 dB](thor-performance/frozen-olaf-s-quest-6600.webp) | [9.05% of pixels, 62.7 dB](thor-performance/frozen-olaf-s-quest-6600.webp) | [16.94% of pixels, 32.6 dB](thor-performance/frozen-olaf-s-quest-6600.webp) |
| Heroes of Ruin | 3900 | 2.60 | 2.29 | 2.37 | 1.82 | [54.36% of pixels, 33.0 dB](thor-performance/heroes-of-ruin-3900.webp) | [5.39% of pixels, 60.2 dB](thor-performance/heroes-of-ruin-3900.webp) | [28.52% of pixels, 43.4 dB](thor-performance/heroes-of-ruin-3900.webp) |
| Hey Pikmin | 1500 | 2.77 | 2.21 | 2.62 | 2.27 | [87.06% of pixels, 40.5 dB](thor-performance/hey-pikmin-1500.webp) | [5.01% of pixels, 49.5 dB](thor-performance/hey-pikmin-1500.webp) | [12.15% of pixels, 35.4 dB](thor-performance/hey-pikmin-1500.webp) |
| Hot Wheels: World's Best Driver | 7200 | 4.36 | 9.79 | 3.15 | 1.94 | [89.36% of pixels, 4.2 dB](thor-performance/hot-wheels-world-s-best-driver-7200.webp) | [0.07% of pixels, 68.6 dB](thor-performance/hot-wheels-world-s-best-driver-7200.webp) | [48.35% of pixels, 25.7 dB](thor-performance/hot-wheels-world-s-best-driver-7200.webp) |
| Hyrule Warriors Legends | 4800 | 4.82 | 3.51 | 3.87 | 3.75 | [66.49% of pixels, 10.5 dB](thor-performance/hyrule-warriors-legends-4800.webp) | [0.0031% of pixels, 93.4 dB](thor-performance/hyrule-warriors-legends-4800.webp) | [35.87% of pixels, 30.0 dB](thor-performance/hyrule-warriors-legends-4800.webp) |
| Ice Age: Continental Drift: Arctic Games | 4200 | 3.97 | 3.32 | 3.70 | 3.18 | [49.92% of pixels, 29.9 dB](thor-performance/ice-age-continental-drift-arctic-games-4200.webp) | [11.89% of pixels, 61.7 dB](thor-performance/ice-age-continental-drift-arctic-games-4200.webp) | [49.34% of pixels, 31.8 dB](thor-performance/ice-age-continental-drift-arctic-games-4200.webp) |
| Jaws: Ultimate Predator | 1800 | 1.67 | 1.56 | 1.51 | 1.53 | [21.55% of pixels, 33.6 dB](thor-performance/jaws-ultimate-predator-1800.webp) | [1.36% of pixels, 69.0 dB](thor-performance/jaws-ultimate-predator-1800.webp) | [10.89% of pixels, 43.1 dB](thor-performance/jaws-ultimate-predator-1800.webp) |
| Jewel Master: Cradle of Egypt 2 3D | 7200 | 1.40 | 0.79 | 0.31 | 0.22 | same | same | same |
| Jewel Master: Cradle of Rome 2 | 600 | 3.06 | 1.41 | 0.33 | 0.34 | same | same | [0.90% of pixels, 27.5 dB](thor-performance/jewel-master-cradle-of-rome-2-600.webp) |
| Kid Icarus: Uprising | 4500 | 7.27 | 1.39 | 1.38 | 1.17 | [58.24% of pixels, 14.2 dB](thor-performance/kid-icarus-uprising-4500.webp) | [11.28% of pixels, 58.3 dB](thor-performance/kid-icarus-uprising-4500.webp) | [45.92% of pixels, 27.9 dB](thor-performance/kid-icarus-uprising-4500.webp) |
| Kung Fu Panda: Showdown of Legendary Legends | 3900 | 6.06 | 3.33 | 3.41 | 3.09 | [48.71% of pixels, 16.0 dB](thor-performance/kung-fu-panda-showdown-of-legendary-legends-3900.webp) | [10.39% of pixels, 56.8 dB](thor-performance/kung-fu-panda-showdown-of-legendary-legends-3900.webp) | [44.06% of pixels, 23.1 dB](thor-performance/kung-fu-panda-showdown-of-legendary-legends-3900.webp) |
| Legend of Zelda The: A Link Between Worlds | 7200 | 1.35 | 1.12 | 1.24 | 0.94 | [8.25% of pixels, 47.5 dB](thor-performance/legend-of-zelda-the-a-link-between-worlds-7200.webp) | [9.06% of pixels, 47.1 dB](thor-performance/legend-of-zelda-the-a-link-between-worlds-7200.webp) | [9.27% of pixels, 44.0 dB](thor-performance/legend-of-zelda-the-a-link-between-worlds-7200.webp) |
| Lord of Magna: Maiden Heaven | 7200 | 8.07 | 5.34 | 4.17 | 3.28 | same | [0.06% of pixels, 85.5 dB](thor-performance/lord-of-magna-maiden-heaven-7200.webp) | [0.06% of pixels, 85.5 dB](thor-performance/lord-of-magna-maiden-heaven-7200.webp) |
| Luigi's Mansion: Dark Moon | 600 | 41.70 | crash | 10.85 | 11.03 |  | [0.61% of pixels, 68.7 dB](thor-performance/luigi-s-mansion-dark-moon-600.webp) | [0.78% of pixels, 49.5 dB](thor-performance/luigi-s-mansion-dark-moon-600.webp) |
| Mahjong Cub3D | 2400 | 2.05 | 0.98 | 1.62 | 1.29 | [1.12% of pixels, 70.5 dB](thor-performance/mahjong-cub3d-2400.webp) | [3.43% of pixels, 66.5 dB](thor-performance/mahjong-cub3d-2400.webp) | [43.35% of pixels, 41.6 dB](thor-performance/mahjong-cub3d-2400.webp) |
| Mario Golf: World Tour | 5700 | 6.06 | 3.89 | 5.94 | 5.25 | [70.70% of pixels, 17.8 dB](thor-performance/mario-golf-world-tour-5700.webp) | [13.61% of pixels, 60.4 dB](thor-performance/mario-golf-world-tour-5700.webp) | [17.45% of pixels, 31.3 dB](thor-performance/mario-golf-world-tour-5700.webp) |
| Mario Kart 7 | 2100 | 2.88 | 1.55 | 2.46 | 2.15 | [3.47% of pixels, 50.7 dB](thor-performance/mario-kart-7-2100.webp) | [3.75% of pixels, 50.1 dB](thor-performance/mario-kart-7-2100.webp) | [5.37% of pixels, 32.6 dB](thor-performance/mario-kart-7-2100.webp) |
| Mario Tennis Open | 5700 | 5.70 | 2.77 | 5.58 | 5.20 | [68.77% of pixels, 12.9 dB](thor-performance/mario-tennis-open-5700.webp) | [5.76% of pixels, 61.3 dB](thor-performance/mario-tennis-open-5700.webp) | [5.73% of pixels, 61.3 dB](thor-performance/mario-tennis-open-5700.webp) |
| Metal Gear Solid: Snake Eater 3D | 1500 | 4.04 | 2.24 | 3.43 | 2.54 | [2.67% of pixels, 58.3 dB](thor-performance/metal-gear-solid-snake-eater-3d-1500.webp) | [36.34% of pixels, 48.6 dB](thor-performance/metal-gear-solid-snake-eater-3d-1500.webp) | [43.93% of pixels, 34.4 dB](thor-performance/metal-gear-solid-snake-eater-3d-1500.webp) |
| Metroid Prime: Federation Force | 4200 | 10.34 | 8.25 | 2.12 | 1.83 | [73.49% of pixels, 21.0 dB](thor-performance/metroid-prime-federation-force-4200.webp) | [19.06% of pixels, 50.9 dB](thor-performance/metroid-prime-federation-force-4200.webp) | [31.48% of pixels, 25.8 dB](thor-performance/metroid-prime-federation-force-4200.webp) |
| Monster 4x4 3D | 1500 | 4.48 | 1.90 | 3.08 | 3.19 | [27.05% of pixels, 19.1 dB](thor-performance/monster-4x4-3d-1500.webp) | [4.86% of pixels, 58.0 dB](thor-performance/monster-4x4-3d-1500.webp) | [5.98% of pixels, 38.3 dB](thor-performance/monster-4x4-3d-1500.webp) |
| Monster Hunter 3 Ultimate | 2100 | 5.65 | crash | 5.02 | 3.36 |  | [0.82% of pixels, 57.2 dB](thor-performance/monster-hunter-3-ultimate-2100.webp) | [1.33% of pixels, 52.8 dB](thor-performance/monster-hunter-3-ultimate-2100.webp) |
| Monster Hunter 4 Ultimate | 7200 | 3.18 | 2.24 | 2.77 | 2.24 | [89.57% of pixels, 35.6 dB](thor-performance/monster-hunter-4-ultimate-7200.webp) | [62.45% of pixels, 35.8 dB](thor-performance/monster-hunter-4-ultimate-7200.webp) | [62.58% of pixels, 35.8 dB](thor-performance/monster-hunter-4-ultimate-7200.webp) |
| Monster Hunter Stories | 7200 | 6.33 | 1.61 | 5.86 | 4.47 | [50.31% of pixels, 38.7 dB](thor-performance/monster-hunter-stories-7200.webp) | [14.00% of pixels, 44.9 dB](thor-performance/monster-hunter-stories-7200.webp) | [21.19% of pixels, 40.8 dB](thor-performance/monster-hunter-stories-7200.webp) |
| Moshi Monsters: Katsuma Unleashed | 3600 | 2.71 | 1.55 | 2.01 | 1.57 | [38.28% of pixels, 33.3 dB](thor-performance/moshi-monsters-katsuma-unleashed-3600.webp) | [0.49% of pixels, 74.6 dB](thor-performance/moshi-monsters-katsuma-unleashed-3600.webp) | [0.49% of pixels, 74.6 dB](thor-performance/moshi-monsters-katsuma-unleashed-3600.webp) |
| NASCAR Unleashed | 6300 | 9.13 | 7.91 | 2.38 | 1.85 | [86.37% of pixels, 39.4 dB](thor-performance/nascar-unleashed-6300.webp) | [0.69% of pixels, 55.9 dB](thor-performance/nascar-unleashed-6300.webp) | [14.47% of pixels, 33.7 dB](thor-performance/nascar-unleashed-6300.webp) |
| New Super Mario Bros. 2 | 7200 | 2.01 | 1.17 | 1.48 | 1.49 | [2.46% of pixels, 40.9 dB](thor-performance/new-super-mario-bros-2-7200.webp) | [4.07% of pixels, 50.6 dB](thor-performance/new-super-mario-bros-2-7200.webp) | [5.07% of pixels, 40.6 dB](thor-performance/new-super-mario-bros-2-7200.webp) |
| Nintendogs Cats: French Bulldog New Friends | 6900 | 10.20 | 5.11 | 7.56 | 4.99 | [22.67% of pixels, 27.0 dB](thor-performance/nintendogs-cats-french-bulldog-new-friends-6900.webp) | [17.93% of pixels, 58.0 dB](thor-performance/nintendogs-cats-french-bulldog-new-friends-6900.webp) | [17.93% of pixels, 58.4 dB](thor-performance/nintendogs-cats-french-bulldog-new-friends-6900.webp) |
| Nintendogs Cats: Golden Retriever New Friends | 1800 | 9.88 | 5.07 | 7.32 | 4.64 | [21.10% of pixels, 32.2 dB](thor-performance/nintendogs-cats-golden-retriever-new-friends-1800.webp) | [16.85% of pixels, 58.9 dB](thor-performance/nintendogs-cats-golden-retriever-new-friends-1800.webp) | [16.85% of pixels, 59.1 dB](thor-performance/nintendogs-cats-golden-retriever-new-friends-1800.webp) |
| Nintendogs Cats: Toy Poodle New Friends | 3000 | 9.96 | 5.29 | 7.32 | 4.66 | [27.40% of pixels, 23.1 dB](thor-performance/nintendogs-cats-toy-poodle-new-friends-3000.webp) | [19.30% of pixels, 58.5 dB](thor-performance/nintendogs-cats-toy-poodle-new-friends-3000.webp) | [19.30% of pixels, 58.5 dB](thor-performance/nintendogs-cats-toy-poodle-new-friends-3000.webp) |
| Paddington: Adventures in London | 1800 | 4.22 | 2.03 | 2.84 | 2.64 | [15.45% of pixels, 30.8 dB](thor-performance/paddington-adventures-in-london-1800.webp) | [8.91% of pixels, 63.0 dB](thor-performance/paddington-adventures-in-london-1800.webp) | [10.47% of pixels, 35.1 dB](thor-performance/paddington-adventures-in-london-1800.webp) |
| Petz Countryside | 7200 | 3.78 | 1.70 | 2.93 | 2.81 | [3.50% of pixels, 35.5 dB](thor-performance/petz-countryside-7200.webp) | [5.34% of pixels, 61.7 dB](thor-performance/petz-countryside-7200.webp) | [21.93% of pixels, 18.7 dB](thor-performance/petz-countryside-7200.webp) |
| Pilotwings Resort | 6300 | 5.83 | 3.30 | 1.39 | 1.29 | [1.40% of pixels, 69.1 dB](thor-performance/pilotwings-resort-6300.webp) | [8.53% of pixels, 62.7 dB](thor-performance/pilotwings-resort-6300.webp) | [9.62% of pixels, 40.7 dB](thor-performance/pilotwings-resort-6300.webp) |
| Pinball Hall of Fame: The Williams Collection | 7200 | 2.16 | 0.91 | 1.92 | 1.64 | [40.74% of pixels, 32.6 dB](thor-performance/pinball-hall-of-fame-the-williams-collection-7200.webp) | [2.71% of pixels, 67.6 dB](thor-performance/pinball-hall-of-fame-the-williams-collection-7200.webp) | [2.71% of pixels, 67.6 dB](thor-performance/pinball-hall-of-fame-the-williams-collection-7200.webp) |
| Planes: Fire Rescue | 2700 | 3.72 | 1.80 | 3.34 | 2.93 | [3.57% of pixels, 49.2 dB](thor-performance/planes-fire-rescue-2700.webp) | [5.90% of pixels, 48.0 dB](thor-performance/planes-fire-rescue-2700.webp) | [41.27% of pixels, 27.8 dB](thor-performance/planes-fire-rescue-2700.webp) |
| Professor Layton and the Azran Legacy | 900 | 0.84 | 0.46 | 0.66 | 0.47 | [45.57% of pixels, 47.6 dB](thor-performance/professor-layton-and-the-azran-legacy-900.webp) | [3.69% of pixels, 66.4 dB](thor-performance/professor-layton-and-the-azran-legacy-900.webp) | [24.34% of pixels, 56.4 dB](thor-performance/professor-layton-and-the-azran-legacy-900.webp) |
| Real Heroes: Firefighter 3D | 7200 | 6.12 | 1.62 | 5.67 | 4.44 | [1.12% of pixels, 69.8 dB](thor-performance/real-heroes-firefighter-3d-7200.webp) | [2.34% of pixels, 68.8 dB](thor-performance/real-heroes-firefighter-3d-7200.webp) | [6.67% of pixels, 60.1 dB](thor-performance/real-heroes-firefighter-3d-7200.webp) |
| Senran Kagura 2: Deep Crimson | 5100 | 3.33 | 2.60 | 2.71 | 2.36 | [23.81% of pixels, 15.9 dB](thor-performance/senran-kagura-2-deep-crimson-5100.webp) | [9.45% of pixels, 58.1 dB](thor-performance/senran-kagura-2-deep-crimson-5100.webp) | [23.06% of pixels, 19.6 dB](thor-performance/senran-kagura-2-deep-crimson-5100.webp) |
| Sonic All-Stars Racing Transformed | 4500 | 10.51 | 2.28 | 9.39 | 6.49 | [69.59% of pixels, 14.5 dB](thor-performance/sonic-all-stars-racing-transformed-4500.webp) | [3.78% of pixels, 60.2 dB](thor-performance/sonic-all-stars-racing-transformed-4500.webp) | [67.28% of pixels, 14.6 dB](thor-performance/sonic-all-stars-racing-transformed-4500.webp) |
| SpongeBob HeroPants | 7200 | 4.89 | 0.71 | 4.45 | 4.02 | [6.26% of pixels, 48.7 dB](thor-performance/spongebob-heropants-7200.webp) | [8.56% of pixels, 57.5 dB](thor-performance/spongebob-heropants-7200.webp) | [12.81% of pixels, 43.5 dB](thor-performance/spongebob-heropants-7200.webp) |
| Super Mario 3D Land | 6600 | 2.04 | 1.47 | 1.90 | 1.46 | [78.94% of pixels, 39.8 dB](thor-performance/super-mario-3d-land-6600.webp) | [6.89% of pixels, 48.5 dB](thor-performance/super-mario-3d-land-6600.webp) | [6.89% of pixels, 48.5 dB](thor-performance/super-mario-3d-land-6600.webp) |
| Tenkai Knights: Brave Battle | 3600 | 5.31 | 3.96 | 4.22 | 3.21 | [4.98% of pixels, 23.0 dB](thor-performance/tenkai-knights-brave-battle-3600.webp) | [0.43% of pixels, 73.8 dB](thor-performance/tenkai-knights-brave-battle-3600.webp) | [1.01% of pixels, 28.1 dB](thor-performance/tenkai-knights-brave-battle-3600.webp) |
| Tom Clancy's Ghost Recon: Shadow Wars | 5100 | 5.58 | 17.89 | 2.56 | 2.41 | [6.95% of pixels, 28.7 dB](thor-performance/tom-clancy-s-ghost-recon-shadow-wars-5100.webp) | [1.98% of pixels, 69.8 dB](thor-performance/tom-clancy-s-ghost-recon-shadow-wars-5100.webp) | [3.15% of pixels, 39.3 dB](thor-performance/tom-clancy-s-ghost-recon-shadow-wars-5100.webp) |
| Top Trumps: NBA All Stars | 7200 | 1.02 | 0.52 | 0.90 | 0.59 | [0.56% of pixels, 75.4 dB](thor-performance/top-trumps-nba-all-stars-7200.webp) | [5.48% of pixels, 64.8 dB](thor-performance/top-trumps-nba-all-stars-7200.webp) | [26.13% of pixels, 43.2 dB](thor-performance/top-trumps-nba-all-stars-7200.webp) |
| Wipeout 2 | 2400 | 3.01 | 1.20 | 2.61 | 2.38 | [3.18% of pixels, 47.3 dB](thor-performance/wipeout-2-2400.webp) | [7.19% of pixels, 63.9 dB](thor-performance/wipeout-2-2400.webp) | [11.03% of pixels, 37.1 dB](thor-performance/wipeout-2-2400.webp) |

Pictures: the screenshots at frames 40 and 420 against master's, from the pair of runs that differ least. The share of pixels that differ, and the PSNR over all of them, higher is closer. Each link opens master's screenshots, then for every build that differs its own and where they differ: master's in grey, the pixels that differ in red, brighter the more they differ.

## Earlier run: master and RF at 3x resolution

2026-12-13, master at 11eceda, both builds at resolution factor 3. RF against master: median 1.80x over 22 states.

| Game | Frame | master | RF | RF pictures |
|---|---:|---:|---:|---|
| Batman: Arkham Origins Blackgate | 5100 | 28.20 | 51.29 | [50.86% of pixels, 22.7 dB](thor-performance/3x/batman-arkham-origins-blackgate-5100.webp) |
| Ben 10: Omniverse | 6000 | 7.10 | 7.06 | [0.23% of pixels, 45.0 dB](thor-performance/3x/ben-10-omniverse-6000.webp) |
| Big Hero 6: Battle in the Bay | 5400 | 10.05 | 6.80 | [42.70% of pixels, 30.9 dB](thor-performance/3x/big-hero-6-battle-in-the-bay-5400.webp) |
| Driver: Renegade | 5100 | 7.97 | 2.92 | [28.67% of pixels, 37.8 dB](thor-performance/3x/driver-renegade-5100.webp) |
| Fire Emblem Echoes: Shadows of Valentia | 7200 | 21.53 | 3.64 | [36.09% of pixels, 41.8 dB](thor-performance/3x/fire-emblem-echoes-shadows-of-valentia-7200.webp) |
| Fire Emblem Fates: Special Edition | 1800 | 18.27 | 2.07 | [16.24% of pixels, 26.7 dB](thor-performance/3x/fire-emblem-fates-special-edition-1800.webp) |
| Hot Wheels: World's Best Driver | 7200 | 13.51 | 13.85 | [89.21% of pixels, 6.0 dB](thor-performance/3x/hot-wheels-world-s-best-driver-7200.webp) |
| Jewel Master: Cradle of Rome 2 | 600 | 10.62 | 2.01 | [1.01% of pixels, 27.6 dB](thor-performance/3x/jewel-master-cradle-of-rome-2-600.webp) |
| Kid Icarus: Uprising | 4500 | 18.26 | 3.65 | [63.44% of pixels, 16.9 dB](thor-performance/3x/kid-icarus-uprising-4500.webp) |
| Lord of Magna: Maiden Heaven | 7200 | 8.95 | 6.10 | [0.04% of pixels, 85.4 dB](thor-performance/3x/lord-of-magna-maiden-heaven-7200.webp) |
| Luigi's Mansion: Dark Moon | 600 | 93.03 | crash |  |
| Mario Golf: World Tour | 5700 | 6.13 | 3.76 | [59.80% of pixels, 30.9 dB](thor-performance/3x/mario-golf-world-tour-5700.webp) |
| Mario Tennis Open | 5700 | 5.80 | 2.78 | [53.20% of pixels, 19.8 dB](thor-performance/3x/mario-tennis-open-5700.webp) |
| Metroid Prime: Federation Force | 4200 | 26.90 | 21.91 | [76.40% of pixels, 16.0 dB](thor-performance/3x/metroid-prime-federation-force-4200.webp) |
| Monster Hunter 3 Ultimate | 2100 | 8.53 | crash |  |
| Monster Hunter Stories | 7200 | 29.42 | 3.52 | [50.38% of pixels, 38.6 dB](thor-performance/3x/monster-hunter-stories-7200.webp) |
| NASCAR Unleashed | 6300 | 13.48 | 9.41 | [86.42% of pixels, 35.2 dB](thor-performance/3x/nascar-unleashed-6300.webp) |
| Nintendogs Cats: French Bulldog New Friends | 6900 | 10.58 | 5.93 | [33.96% of pixels, 26.6 dB](thor-performance/3x/nintendogs-cats-french-bulldog-new-friends-6900.webp) |
| Nintendogs Cats: Golden Retriever New Friends | 1800 | 10.34 | 5.67 | [37.72% of pixels, 30.1 dB](thor-performance/3x/nintendogs-cats-golden-retriever-new-friends-1800.webp) |
| Nintendogs Cats: Toy Poodle New Friends | 3000 | 10.17 | 5.69 | [36.30% of pixels, 24.5 dB](thor-performance/3x/nintendogs-cats-toy-poodle-new-friends-3000.webp) |
| Pilotwings Resort | 6300 | 17.30 | 7.03 | [8.83% of pixels, 48.3 dB](thor-performance/3x/pilotwings-resort-6300.webp) |
| Professor Layton and the Azran Legacy | 900 | 6.06 | 2.03 | [16.33% of pixels, 55.8 dB](thor-performance/3x/professor-layton-and-the-azran-legacy-900.webp) |
| Sonic All-Stars Racing Transformed | 4500 | 11.43 | 6.32 | [65.11% of pixels, 22.8 dB](thor-performance/3x/sonic-all-stars-racing-transformed-4500.webp) |
| Tom Clancy's Ghost Recon: Shadow Wars | 5100 | 38.73 | 29.45 | [7.91% of pixels, 28.3 dB](thor-performance/3x/tom-clancy-s-ghost-recon-shadow-wars-5100.webp) |

Pictures as above, drawn at a third of their size.
