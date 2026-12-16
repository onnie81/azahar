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

| Game | Frame | master | RF | gt off | gt 1 ahead | RF pictures | gt pictures |
|---|---:|---:|---:|---:|---:|---|---|
| Adventure Time: Finn Jake Investigations | 7200 | 4.99 | 4.69 | 2.84 | 2.43 | differ | differ |
| Batman: Arkham Origins Blackgate | 5100 | 7.95 | 28.02 | 1.96 | 1.41 | differ | differ |
| Ben 10: Omniverse | 6000 | 4.54 | 6.17 | 3.87 | 2.07 | same | differ |
| Ben 10: Omniverse 2 | 7200 | 3.53 | 5.15 | 3.14 | 1.50 | differ | differ |
| Big Hero 6: Battle in the Bay | 5400 | 5.53 | 7.03 | 4.96 | 1.16 | differ | differ |
| Bravely Default | 4500 | 4.28 | 4.77 | 4.07 | 2.97 | same | differ |
| Captain America: Super Soldier | 6900 | 6.06 | 1.23 | 5.46 | 4.86 | differ | differ |
| Castlevania: Lords of Shadow: Mirror of Fate | 4800 | 10.47 | 3.30 | 8.81 | 7.25 | differ | differ |
| Classic Games Overload: Card Puzzle Edition | 900 | 3.20 | 4.21 | 2.82 | 2.19 | differ | differ |
| Disney Magical World 2 | 600 | 4.91 | 3.70 | 4.02 | 3.77 | differ | same |
| Driver: Renegade | 5100 | 2.78 | 2.55 | 2.68 | 2.08 | differ | differ |
| FIFA Soccer 13 | 6900 | 2.69 | 1.31 | 2.47 | 2.14 | differ | differ |
| Finding Nemo: Escape to the Big Blue: Special Edition | 600 | 5.17 | 2.62 | 3.70 | 3.37 | same | same |
| Fire Emblem Echoes: Shadows of Valentia | 7200 | 7.64 | 1.59 | 1.65 | 1.47 | differ | differ |
| Fire Emblem Fates: Special Edition | 1800 | 5.43 | 1.18 | 1.27 | 0.88 | differ | differ |
| Frogger 3D | 6000 | 5.01 | 3.62 | 3.66 | 3.49 | differ | differ |
| Frozen: Olaf's Quest | 6600 | 4.20 | 5.87 | 3.89 | 1.81 | differ | differ |
| Heroes of Ruin | 3900 | 2.60 | 2.29 | 2.37 | 1.82 | differ | differ |
| Hey Pikmin | 1500 | 2.77 | 2.21 | 2.62 | 2.27 | differ | differ |
| Hot Wheels: World's Best Driver | 7200 | 4.36 | 9.79 | 3.15 | 1.94 | differ | same |
| Hyrule Warriors Legends | 4800 | 4.82 | 3.51 | 3.87 | 3.75 | differ | same |
| Ice Age: Continental Drift: Arctic Games | 4200 | 3.97 | 3.32 | 3.70 | 3.18 | differ | differ |
| Jaws: Ultimate Predator | 1800 | 1.67 | 1.56 | 1.51 | 1.53 | differ | same |
| Jewel Master: Cradle of Egypt 2 3D | 7200 | 1.40 | 0.79 | 0.31 | 0.22 | same | same |
| Jewel Master: Cradle of Rome 2 | 600 | 3.06 | 1.41 | 0.33 | 0.34 | same | same |
| Kid Icarus: Uprising | 4500 | 7.27 | 1.39 | 1.38 | 1.17 | differ | differ |
| Kung Fu Panda: Showdown of Legendary Legends | 3900 | 6.06 | 3.33 | 3.41 | 3.09 | differ | differ |
| Legend of Zelda The: A Link Between Worlds | 7200 | 1.35 | 1.12 | 1.24 | 0.94 | differ | differ |
| Lord of Magna: Maiden Heaven | 7200 | 8.07 | 5.34 | 4.17 | 3.28 | same | differ |
| Luigi's Mansion: Dark Moon | 600 | 41.70 | crash | 10.85 | 11.03 |  | differ |
| Mahjong Cub3D | 2400 | 2.05 | 0.98 | 1.62 | 1.29 | differ | differ |
| Mario Golf: World Tour | 5700 | 6.06 | 3.89 | 5.94 | 5.25 | differ | differ |
| Mario Kart 7 | 2100 | 2.88 | 1.55 | 2.46 | 2.15 | differ | differ |
| Mario Tennis Open | 5700 | 5.70 | 2.77 | 5.58 | 5.20 | differ | differ |
| Metal Gear Solid: Snake Eater 3D | 1500 | 4.04 | 2.24 | 3.43 | 2.54 | differ | differ |
| Metroid Prime: Federation Force | 4200 | 10.34 | 8.25 | 2.12 | 1.83 | differ | differ |
| Monster 4x4 3D | 1500 | 4.48 | 1.90 | 3.08 | 3.19 | differ | differ |
| Monster Hunter 3 Ultimate | 2100 | 5.65 | crash | 5.02 | 3.36 |  | differ |
| Monster Hunter 4 Ultimate | 7200 | 3.18 | 2.24 | 2.77 | 2.24 | differ | differ |
| Monster Hunter Stories | 7200 | 6.33 | 1.61 | 5.86 | 4.47 | differ | differ |
| Moshi Monsters: Katsuma Unleashed | 3600 | 2.71 | 1.55 | 2.01 | 1.57 | differ | differ |
| NASCAR Unleashed | 6300 | 9.13 | 7.91 | 2.38 | 1.85 | differ | differ |
| New Super Mario Bros. 2 | 7200 | 2.01 | 1.17 | 1.48 | 1.49 | differ | differ |
| Nintendogs Cats: French Bulldog New Friends | 6900 | 10.20 | 5.11 | 7.56 | 4.99 | differ | differ |
| Nintendogs Cats: Golden Retriever New Friends | 1800 | 9.88 | 5.07 | 7.32 | 4.64 | differ | differ |
| Nintendogs Cats: Toy Poodle New Friends | 3000 | 9.96 | 5.29 | 7.32 | 4.66 | differ | differ |
| Paddington: Adventures in London | 1800 | 4.22 | 2.03 | 2.84 | 2.64 | same | same |
| Petz Countryside | 7200 | 3.78 | 1.70 | 2.93 | 2.81 | differ | differ |
| Pilotwings Resort | 6300 | 5.83 | 3.30 | 1.39 | 1.29 | differ | differ |
| Pinball Hall of Fame: The Williams Collection | 7200 | 2.16 | 0.91 | 1.92 | 1.64 | differ | differ |
| Planes: Fire Rescue | 2700 | 3.72 | 1.80 | 3.34 | 2.93 | differ | differ |
| Professor Layton and the Azran Legacy | 900 | 0.84 | 0.46 | 0.66 | 0.47 | differ | differ |
| Real Heroes: Firefighter 3D | 7200 | 6.12 | 1.62 | 5.67 | 4.44 | differ | differ |
| Senran Kagura 2: Deep Crimson | 5100 | 3.33 | 2.60 | 2.71 | 2.36 | same | same |
| Sonic All-Stars Racing Transformed | 4500 | 10.51 | 2.28 | 9.39 | 6.49 | differ | differ |
| SpongeBob HeroPants | 7200 | 4.89 | 0.71 | 4.45 | 4.02 | differ | differ |
| Super Mario 3D Land | 6600 | 2.04 | 1.47 | 1.90 | 1.46 | differ | differ |
| Tenkai Knights: Brave Battle | 3600 | 5.31 | 3.96 | 4.22 | 3.21 | differ | differ |
| Tom Clancy's Ghost Recon: Shadow Wars | 5100 | 5.58 | 17.89 | 2.56 | 2.41 | differ | differ |
| Top Trumps: NBA All Stars | 7200 | 1.02 | 0.52 | 0.90 | 0.59 | differ | differ |
| Wipeout 2 | 2400 | 3.01 | 1.20 | 2.61 | 2.38 | differ | differ |

Pictures: whether the screenshots at frames 40 and 420 match master's.

## Earlier run: master and RF at 3x resolution

2026-12-13, master at 11eceda, both builds at resolution factor 3. RF against master: median 1.80x over 22 states.

| Game | Frame | master | RF | RF pictures |
|---|---:|---:|---:|---|
| Batman: Arkham Origins Blackgate | 5100 | 28.20 | 51.29 | differ |
| Ben 10: Omniverse | 6000 | 7.10 | 7.06 | differ |
| Big Hero 6: Battle in the Bay | 5400 | 10.05 | 6.80 | differ |
| Driver: Renegade | 5100 | 7.97 | 2.92 | differ |
| Fire Emblem Echoes: Shadows of Valentia | 7200 | 21.53 | 3.64 | differ |
| Fire Emblem Fates: Special Edition | 1800 | 18.27 | 2.07 | differ |
| Hot Wheels: World's Best Driver | 7200 | 13.51 | 13.85 | differ |
| Jewel Master: Cradle of Rome 2 | 600 | 10.62 | 2.01 | same |
| Kid Icarus: Uprising | 4500 | 18.26 | 3.65 | differ |
| Lord of Magna: Maiden Heaven | 7200 | 8.95 | 6.10 | differ |
| Luigi's Mansion: Dark Moon | 600 | 93.03 | crash |  |
| Mario Golf: World Tour | 5700 | 6.13 | 3.76 | differ |
| Mario Tennis Open | 5700 | 5.80 | 2.78 | differ |
| Metroid Prime: Federation Force | 4200 | 26.90 | 21.91 | differ |
| Monster Hunter 3 Ultimate | 2100 | 8.53 | crash |  |
| Monster Hunter Stories | 7200 | 29.42 | 3.52 | differ |
| NASCAR Unleashed | 6300 | 13.48 | 9.41 | differ |
| Nintendogs Cats: French Bulldog New Friends | 6900 | 10.58 | 5.93 | differ |
| Nintendogs Cats: Golden Retriever New Friends | 1800 | 10.34 | 5.67 | differ |
| Nintendogs Cats: Toy Poodle New Friends | 3000 | 10.17 | 5.69 | differ |
| Pilotwings Resort | 6300 | 17.30 | 7.03 | differ |
| Professor Layton and the Azran Legacy | 900 | 6.06 | 2.03 | differ |
| Sonic All-Stars Racing Transformed | 4500 | 11.43 | 6.32 | differ |
| Tom Clancy's Ghost Recon: Shadow Wars | 5100 | 38.73 | 29.45 | differ |
