# Thor performance: master, RF and thor-master-gt

Mean frame time in ms, lower is faster. 16 of 61 states measured, last result 2026-12-16 02:21 UTC.

| Build | Commit |
|---|---|
| master | 6d60f10, plus the two fixes it needs to run these states: loading save states from before the HLE DSP changes, and defining medp in Vulkan fragment shaders (#2890 crash) |
| RF | b36570a |
| thor-master-gt | 2c1570e (release thor-gt-2c1570e) |

Thor, Turnip v27.0.0-R3. Each state is loaded from a save state and run for 450 frames; the mean is over frames 61 to 450 and over 3 runs. The emulated clock is fixed and the cores run on CPUs 3 to 7. The harness sets nothing else, so every build runs at its own default settings. thor-master-gt is measured with the GPU thread off and one frame ahead.

## Against master

| Build | States | Median speed | Faster by 2% or more | Slower by 2% or more |
|---|---|---|---|---|
| RF | 14 | 1.53x | 10 | 4 |
| thor-master-gt, GPU thread off | 16 | 1.66x | 16 | 0 |
| thor-master-gt, one frame ahead | 16 | 3.12x | 16 | 0 |

## Against RF

| Build | States | Median speed | Faster by 2% or more | Slower by 2% or more |
|---|---|---|---|---|
| thor-master-gt, GPU thread off | 14 | 1.14x | 7 | 6 |
| thor-master-gt, one frame ahead | 14 | 1.48x | 11 | 3 |

Crashed states: master 0, RF 2, thor-master-gt off 0, thor-master-gt one ahead 0.

## By state

| Game | Frame | master | RF | gt off | gt 1 ahead | RF pictures | gt pictures |
|---|---:|---:|---:|---:|---:|---|---|
| Adventure Time: Finn Jake Investigations | 7200 | | | | | pending | |
| Batman: Arkham Origins Blackgate | 5100 | 7.95 | 28.02 | 1.96 | 1.41 | differ | differ |
| Ben 10: Omniverse | 6000 | 4.54 | 6.17 | 3.87 | 2.07 | same | differ |
| Ben 10: Omniverse 2 | 7200 | | | | | pending | |
| Big Hero 6: Battle in the Bay | 5400 | 5.53 | 7.03 | 4.96 | 1.16 | differ | differ |
| Bravely Default | 4500 | | | | | pending | |
| Captain America: Super Soldier | 6900 | | | | | pending | |
| Castlevania: Lords of Shadow: Mirror of Fate | 4800 | | | | | pending | |
| Classic Games Overload: Card Puzzle Edition | 900 | | | | | pending | |
| Disney Magical World 2 | 600 | | | | | pending | |
| Driver: Renegade | 5100 | 2.78 | 2.55 | 2.68 | 2.08 | differ | differ |
| FIFA Soccer 13 | 6900 | | | | | pending | |
| Finding Nemo: Escape to the Big Blue: Special Edition | 600 | | | | | pending | |
| Fire Emblem Echoes: Shadows of Valentia | 7200 | 7.64 | 1.59 | 1.65 | 1.47 | differ | differ |
| Fire Emblem Fates: Special Edition | 1800 | 5.43 | 1.18 | 1.27 | 0.88 | differ | differ |
| Frogger 3D | 6000 | | | | | pending | |
| Frozen: Olaf's Quest | 6600 | | | | | pending | |
| Heroes of Ruin | 3900 | | | | | pending | |
| Hey Pikmin | 1500 | | | | | pending | |
| Hot Wheels: World's Best Driver | 7200 | 4.36 | 9.79 | 3.15 | 1.94 | differ | same |
| Hyrule Warriors Legends | 4800 | | | | | pending | |
| Ice Age: Continental Drift: Arctic Games | 4200 | | | | | pending | |
| Jaws: Ultimate Predator | 1800 | | | | | pending | |
| Jewel Master: Cradle of Egypt 2 3D | 7200 | | | | | pending | |
| Jewel Master: Cradle of Rome 2 | 600 | 3.06 | 1.41 | 0.33 | 0.34 | same | same |
| Kid Icarus: Uprising | 4500 | 7.27 | 1.39 | 1.38 | 1.17 | differ | differ |
| Kung Fu Panda: Showdown of Legendary Legends | 3900 | | | | | pending | |
| Legend of Zelda The: A Link Between Worlds | 7200 | | | | | pending | |
| Lord of Magna: Maiden Heaven | 7200 | 8.07 | 5.34 | 4.17 | 3.28 | same | differ |
| Luigi's Mansion: Dark Moon | 600 | 41.70 | crash | 10.85 | 11.03 |  | differ |
| Mahjong Cub3D | 2400 | | | | | pending | |
| Mario Golf: World Tour | 5700 | 6.06 | 3.89 | 5.94 | 5.25 | differ | differ |
| Mario Kart 7 | 2100 | | | | | pending | |
| Mario Tennis Open | 5700 | 5.70 | 2.77 | 5.58 | 5.20 | differ | differ |
| Metal Gear Solid: Snake Eater 3D | 1500 | | | | | pending | |
| Metroid Prime: Federation Force | 4200 | 10.34 | 8.25 | 2.12 | 1.83 | differ | differ |
| Monster 4x4 3D | 1500 | | | | | pending | |
| Monster Hunter 3 Ultimate | 2100 | 5.65 | crash | 5.02 | 3.36 |  | differ |
| Monster Hunter 4 Ultimate | 7200 | | | | | pending | |
| Monster Hunter Stories | 7200 | 6.33 | 1.61 | 5.86 | 4.47 | differ | differ |
| Moshi Monsters: Katsuma Unleashed | 3600 | | | | | pending | |
| NASCAR Unleashed | 6300 | | | | | pending | |
| New Super Mario Bros. 2 | 7200 | | | | | pending | |
| Nintendogs Cats: French Bulldog New Friends | 6900 | | | | | pending | |
| Nintendogs Cats: Golden Retriever New Friends | 1800 | | | | | pending | |
| Nintendogs Cats: Toy Poodle New Friends | 3000 | | | | | pending | |
| Paddington: Adventures in London | 1800 | | | | | pending | |
| Petz Countryside | 7200 | | | | | pending | |
| Pilotwings Resort | 6300 | | | | | pending | |
| Pinball Hall of Fame: The Williams Collection | 7200 | | | | | pending | |
| Planes: Fire Rescue | 2700 | | | | | pending | |
| Professor Layton and the Azran Legacy | 900 | | | | | pending | |
| Real Heroes: Firefighter 3D | 7200 | | | | | pending | |
| Senran Kagura 2: Deep Crimson | 5100 | | | | | pending | |
| Sonic All-Stars Racing Transformed | 4500 | | | | | pending | |
| SpongeBob HeroPants | 7200 | | | | | pending | |
| Super Mario 3D Land | 6600 | | | | | pending | |
| Tenkai Knights: Brave Battle | 3600 | | | | | pending | |
| Tom Clancy's Ghost Recon: Shadow Wars | 5100 | | | | | pending | |
| Top Trumps: NBA All Stars | 7200 | | | | | pending | |
| Wipeout 2 | 2400 | | | | | pending | |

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
