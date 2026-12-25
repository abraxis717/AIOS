# S10: the same work with and without placement

Development host: virtual machine, Linux, Intel Xeon 2.10 GHz, GCC Release build, `aios_placement 60 9`.
Discussed in [docs/topology.md](../docs/topology.md).

4 logical processors for this process, 4 cores, 1 nodes; 9 rounds of 60 ms

| Work | Lanes | Beside it | Policy | Runs/s | Middle half | Against system | Runs/s of the others against system |
|--|--|--|--|--|--|--|--|
| tiny | 1 | nothing | system | 4242777 | 3911807 to 5116497 | 1.00 | |
| tiny | 1 | nothing | processors | 4889484 | 4107415 to 5164296 | 1.15 | |
| tiny | 1 | nothing | cores | 4588930 | 3932719 to 5089383 | 1.08 | |
| tiny | 1 | nothing | node | 4333089 | 4071310 to 5127546 | 1.02 | |
| tiny | 1 | nothing | processors, 1 reserved | 4262007 | 4048048 to 4882452 | 1.00 | |
| tiny | 1 | busy threads | system | 4153572 | 4000538 to 5280666 | 1.00 | 1.00 |
| tiny | 1 | busy threads | processors | 4345128 | 3985273 to 5086338 | 1.05 | 1.01 |
| tiny | 1 | busy threads | cores | 4458728 | 4391411 to 5166211 | 1.07 | 1.01 |
| tiny | 1 | busy threads | node | 4091173 | 4032556 to 4327627 | 0.98 | 1.02 |
| tiny | 1 | busy threads | processors, 1 reserved | 4190541 | 3998816 to 5062193 | 1.01 | 1.02 |
| tiny | 2 | nothing | system | 835290 | 809261 to 841429 | 1.00 | |
| tiny | 2 | nothing | processors | 848114 | 798089 to 915196 | 1.02 | |
| tiny | 2 | nothing | cores | 793768 | 775396 to 876331 | 0.95 | |
| tiny | 2 | nothing | node | 837926 | 811883 to 872491 | 1.00 | |
| tiny | 2 | nothing | processors, 1 reserved | 858183 | 807929 to 879127 | 1.03 | |
| tiny | 2 | busy threads | system | 884251 | 851347 to 953135 | 1.00 | 1.00 |
| tiny | 2 | busy threads | processors | 841014 | 820077 to 859488 | 0.95 | 1.01 |
| tiny | 2 | busy threads | cores | 856565 | 834346 to 1155316 | 0.97 | 0.96 |
| tiny | 2 | busy threads | node | 853330 | 835906 to 931045 | 0.97 | 1.00 |
| tiny | 2 | busy threads | processors, 1 reserved | 1526999 | 965581 to 4409753 | 1.73 | 1.00 |
| tiny | 4 | nothing | system | 859746 | 851779 to 883992 | 1.00 | |
| tiny | 4 | nothing | processors | 822488 | 776894 to 843375 | 0.96 | |
| tiny | 4 | nothing | cores | 850693 | 812585 to 864364 | 0.99 | |
| tiny | 4 | nothing | node | 814711 | 793268 to 898738 | 0.95 | |
| tiny | 4 | nothing | processors, 1 reserved | 1348226 | 1251067 to 1390395 | 1.57 | |
| tiny | 4 | busy threads | system | 2065600 | 2056131 to 2332851 | 1.00 | 1.00 |
| tiny | 4 | busy threads | processors | 2467967 | 2101312 to 2503281 | 1.19 | 0.88 |
| tiny | 4 | busy threads | cores | 2376341 | 2149942 to 2442513 | 1.15 | 0.88 |
| tiny | 4 | busy threads | node | 2400942 | 2384884 to 2569527 | 1.16 | 0.96 |
| tiny | 4 | busy threads | processors, 1 reserved | 2458026 | 2438028 to 2516892 | 1.19 | 0.97 |
| memory | 1 | nothing | system | 12358 | 11567 to 14715 | 1.00 | |
| memory | 1 | nothing | processors | 12894 | 11816 to 16126 | 1.04 | |
| memory | 1 | nothing | cores | 16628 | 14359 to 17587 | 1.35 | |
| memory | 1 | nothing | node | 12659 | 10599 to 19585 | 1.02 | |
| memory | 1 | nothing | processors, 1 reserved | 11481 | 10635 to 16598 | 0.93 | |
| memory | 1 | busy threads | system | 14693 | 12464 to 16309 | 1.00 | 1.00 |
| memory | 1 | busy threads | processors | 11010 | 10097 to 14255 | 0.75 | 1.00 |
| memory | 1 | busy threads | cores | 10237 | 9207 to 12638 | 0.70 | 1.00 |
| memory | 1 | busy threads | node | 11295 | 10526 to 15101 | 0.77 | 1.00 |
| memory | 1 | busy threads | processors, 1 reserved | 10973 | 9933 to 16107 | 0.75 | 0.99 |
| memory | 2 | nothing | system | 38512 | 35287 to 38910 | 1.00 | |
| memory | 2 | nothing | processors | 39446 | 36768 to 40579 | 1.02 | |
| memory | 2 | nothing | cores | 38159 | 35180 to 39074 | 0.99 | |
| memory | 2 | nothing | node | 37734 | 36128 to 42192 | 0.98 | |
| memory | 2 | nothing | processors, 1 reserved | 37347 | 35473 to 40502 | 0.97 | |
| memory | 2 | busy threads | system | 37013 | 32294 to 40006 | 1.00 | 1.00 |
| memory | 2 | busy threads | processors | 38620 | 37840 to 41054 | 1.04 | 1.00 |
| memory | 2 | busy threads | cores | 39178 | 37160 to 40268 | 1.06 | 0.96 |
| memory | 2 | busy threads | node | 37437 | 34860 to 37675 | 1.01 | 0.98 |
| memory | 2 | busy threads | processors, 1 reserved | 37938 | 35084 to 38629 | 1.03 | 0.99 |
| memory | 4 | nothing | system | 73349 | 70510 to 75232 | 1.00 | |
| memory | 4 | nothing | processors | 76936 | 74128 to 80416 | 1.05 | |
| memory | 4 | nothing | cores | 74097 | 64399 to 75935 | 1.01 | |
| memory | 4 | nothing | node | 74336 | 70564 to 77068 | 1.01 | |
| memory | 4 | nothing | processors, 1 reserved | 55687 | 53204 to 59543 | 0.76 | |
| memory | 4 | busy threads | system | 34339 | 30517 to 34891 | 1.00 | 1.00 |
| memory | 4 | busy threads | processors | 32679 | 31658 to 34271 | 0.95 | 1.00 |
| memory | 4 | busy threads | cores | 33351 | 31558 to 35367 | 0.97 | 1.00 |
| memory | 4 | busy threads | node | 27529 | 26319 to 30411 | 0.80 | 1.16 |
| memory | 4 | busy threads | processors, 1 reserved | 27920 | 25829 to 29842 | 0.81 | 1.16 |
| compute | 1 | nothing | system | 26389 | 25643 to 27419 | 1.00 | |
| compute | 1 | nothing | processors | 26194 | 24668 to 26994 | 0.99 | |
| compute | 1 | nothing | cores | 26827 | 26130 to 27662 | 1.02 | |
| compute | 1 | nothing | node | 26002 | 25182 to 27000 | 0.99 | |
| compute | 1 | nothing | processors, 1 reserved | 26025 | 25818 to 27547 | 0.99 | |
| compute | 1 | busy threads | system | 27574 | 27121 to 28134 | 1.00 | 1.00 |
| compute | 1 | busy threads | processors | 27498 | 27397 to 27853 | 1.00 | 0.99 |
| compute | 1 | busy threads | cores | 27854 | 27365 to 28099 | 1.01 | 1.00 |
| compute | 1 | busy threads | node | 27594 | 27053 to 28269 | 1.00 | 1.00 |
| compute | 1 | busy threads | processors, 1 reserved | 27980 | 27278 to 28298 | 1.01 | 1.01 |
| compute | 2 | nothing | system | 54154 | 54040 to 55066 | 1.00 | |
| compute | 2 | nothing | processors | 53692 | 53293 to 53993 | 0.99 | |
| compute | 2 | nothing | cores | 53493 | 52976 to 53908 | 0.99 | |
| compute | 2 | nothing | node | 54042 | 53880 to 54997 | 1.00 | |
| compute | 2 | nothing | processors, 1 reserved | 53532 | 53141 to 54658 | 0.99 | |
| compute | 2 | busy threads | system | 53786 | 45623 to 54422 | 1.00 | 1.00 |
| compute | 2 | busy threads | processors | 53926 | 52167 to 54507 | 1.00 | 1.01 |
| compute | 2 | busy threads | cores | 54377 | 53900 to 54823 | 1.01 | 0.99 |
| compute | 2 | busy threads | node | 53929 | 50538 to 54850 | 1.00 | 1.01 |
| compute | 2 | busy threads | processors, 1 reserved | 54094 | 27982 to 54411 | 1.01 | 1.01 |
| compute | 4 | nothing | system | 106112 | 103590 to 109471 | 1.00 | |
| compute | 4 | nothing | processors | 107704 | 105709 to 109206 | 1.02 | |
| compute | 4 | nothing | cores | 109181 | 108329 to 109267 | 1.03 | |
| compute | 4 | nothing | node | 109551 | 106722 to 110900 | 1.03 | |
| compute | 4 | nothing | processors, 1 reserved | 82651 | 82433 to 83018 | 0.78 | |
| compute | 4 | busy threads | system | 45628 | 44951 to 46373 | 1.00 | 1.00 |
| compute | 4 | busy threads | processors | 44360 | 44191 to 44663 | 0.97 | 1.01 |
| compute | 4 | busy threads | cores | 54509 | 52917 to 55013 | 1.19 | 0.86 |
| compute | 4 | busy threads | node | 45075 | 44155 to 46779 | 0.99 | 0.99 |
| compute | 4 | busy threads | processors, 1 reserved | 45053 | 37319 to 45621 | 0.99 | 1.02 |
