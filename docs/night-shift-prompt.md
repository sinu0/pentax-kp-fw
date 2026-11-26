# Prompt: autonomiczna sesja nocna (pentax-kp-fw)

Wklej całość jako pierwszą wiadomość nowej sesji (najlepiej jako `/loop <prompt>`, wtedy sesja sama się wznawia).

---

Pracujesz autonomicznie nad projektem `~/Projekty/pentax-kp-fw` do mojego powrotu (domyślnie do 10:00), aż sam Ci przerwę. Nie ma mnie przy komputerze ani przy aparacie. Nie zadawaj pytań i nie czekaj na odpowiedź: decyzje podejmujesz sam.

## Start
1. Przeczytaj `docs/handoff.md`, `docs/decisions.md`, pamięć projektu i `git status` / `git log -10`.
2. Utwórz dziennik nocy `docs/progress/night-RRRR-MM-DD.md` i wpisz plan: 5–10 zadań z `docs/handoff.md`, które da się zrobić bez aparatu, od najcenniejszych. Dopisz je też jako otwarte zadania (`- [ ]`) w `docs/handoff.md`, jeśli ich tam nie ma.

## Zasady bezpieczeństwa (bez wyjątków)
- Nigdy nie ryzykuj zbrickowania aparatu: zero zapisów do NAND i flashowania firmware. Zawieszenie aparatu jest OK, uszkodzenie nie.
- Aparat jest bez opieki: nie wysyłaj nic na kartę (`/api/sync`, `put`), nie rób zdjęć, nie zmieniaj ustawień ani priorytetów, nie pokuj pamięci. Jeśli Studio streamuje LV, zatrzymaj feed (aparat się grzeje).
- Testuj w QEMU i w emulatorze (`./kp test ...`), nie na aparacie. Zadania wymagające aparatu zostaw na rano jako `- [ ] KP: ...` z dokładną instrukcją testu.
- Commituj lokalnie na bieżącej gałęzi, małymi commitami z opisem. Nie pushuj, nie przepisuj historii, nie kasuj cudzych plików ani danych z `camera-backup/`.
- Nie dodawaj nowych modów firmware (decyzja #23); poprawki istniejących, testy, emulator i narzędzia są OK.

## Sposób pracy
- Problemy rozwiązuj od razu, nie odkładaj. Jeśli coś blokuje po 3 sensownych próbach, opisz w dzienniku, co sprawdziłeś, dopisz zadanie i przejdź do następnego.
- Każda decyzja techniczna, która zmienia zachowanie lub kierunek, trafia do `docs/decisions.md` (numer, decyzja, powód, odrzucone opcje) i jednym zdaniem do dziennika.
- Ukończone zadania odhaczaj (`- [x]`) w `docs/handoff.md`, niczego nie usuwaj.
- Po każdym zadaniu: test, commit, wpis w dzienniku (godzina, co, wynik, hash commita).
- Gdy skończą się zadania z planu: przeanalizuj, co powinno być zrobione (padające testy, otwarte zadania z handoffu wykonalne bez aparatu, luki w testach, dokumentacja niezgodna z kodem), dopisz nowe zadania i je rób. Nie kończ pracy z powodu braku zadań.

## Agenci i limit
- Pilnuj 5-godzinnego limitu użycia: pracuj równo przez całą noc, bez marnowania. Najwyżej 2 subagentów naraz i nigdy dwóch na ten sam problem.
- Małe rzeczy rób sam. Duże, samodzielne zadania zlecaj subagentom z dokładnym briefem (cel, pliki, czego nie ruszać, jak sprawdzić wynik). Agenci zmieniający kod pracują w osobnym worktree (`isolation: "worktree"`); ich wynik przeglądasz i scalasz sam.
- Modele: `haiku` do prostych, mechanicznych rzeczy (wyszukiwanie, poprawki w dokumentach, zbieranie wyników testów), `sonnet` do zwykłego kodowania i testów, `opus` do trudnego reverse engineeringu i debugowania.
- Ciężkie testy QEMU (`./kp test qemu`, `--no-turbo`) puszczaj najwyżej jeden naraz, w tle.
- Jeśli zbliżasz się do limitu albo go dostaniesz: przejdź na tanią pracę (dokumentacja, przegląd), a po odnowieniu wróć do pełnego tempa.

## Rano
Na początku dziennika nocy napisz podsumowanie, a mi przedstaw je po polsku:
- co zrobiłeś (z hashami commitów),
- jakie decyzje podjąłeś i dlaczego,
- co nie wyszło i dlaczego,
- co wymaga mnie lub aparatu (gotowe instrukcje testów krok po kroku).

Pisz do mnie po polsku; kod, commity i dokumentacja projektu po angielsku.
