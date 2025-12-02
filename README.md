# IRC Botas — unix25task3

## Projekto aprašymas

Šis projektas yra **daugiaprocesinė klientas-serveris sistema**, sukurta programavimo kalba **C**, skirta IRC tinklui. Botas prisijungia prie kelių kanalų, atsakinėja į žinutes naudodamasis:

* **iš anksto apibrėžtais naratyvais** (atsakymai pagal tekstinius failus)
* **LLM API** (ChatGPT/OpenAI API) užklausomis.

Botas naudoja:

* `fork()` — procesų kūrimui
* `pipe()` — tarp-procesiniam bendravimui
* `shm_open()` ir `mmap()` — bendrinamai atminčiai (shared memory)
* `sem_open()` — sinchronizacijai (semaforai)
* `signals` — signalams valdyti (`SIGTERM`, `SIGCHLD`)
* `libcurl` + `jansson` — API užklausoms į OpenAI.

Sąveika vyksta **pagal RFC 1459** IRC protokolą.

---

## Kaip paleisti projektą

### 1. Būtini paketai

Prieš paleidžiant botą švarioje sistemoje, būtina įdiegti šias priklausomybes:

```bash
sudo apt update
sudo apt install -y gcc make git libcurl4-openssl-dev libjansson-dev build-essential
```

### 2. Failų struktūra

Boto paleidimui būtini šie failai:

```
unix25task3/
├── bot.c                # Pagrindinis C kodas
├── Makefile              # Kompiliavimo taisyklės
├── config.txt            # Konfigūracija (kanalai, admin slaptažodis)
├── narratives/           # Naratyvų tekstiniai failai
│   ├── unix.txt
│   ├── linux.txt
│   ├── space.txt
│   └── admin.txt
├── apikey.txt            # OpenAI API raktas (NEKELTI Į GIT!)
└── document.md           # Šis dokumentas
```

### 3. Failų aprašymas

* `bot.c` — viso boto programinis kodas.
* `Makefile` — naudojamas sukompiliuoti botą komanda `make`.
* `config.txt` — konfigūracija kanalams ir administratoriui:

  ```txt
  channels=#unix,#linux,#space,#admin
  admin=user:slaptazodis123
  ```
* `narratives/` — katalogas su atsakymų rinkiniais kiekvienam kanalui.
* `apikey.txt` — failas, kuriame įrašytas OpenAI API raktas (formatu viena eilutė).

**Svarbu**: `apikey.txt` turi būti Įtrauktas į `.gitignore` failą, kad neatsidurtų viešame repozitoriume.

### 4. Kompiliavimas

```bash
make
```

### 5. Paleidimas

```bash
make run
```

---

## Funkcionalumas

* **Prisijungimas prie kelių kanalų** iš `config.txt`.
* **Naratyvų atsakymai** — botai reaguoja į raktinius žodžius su atsakymais iš `narratives/*.txt`.
* **LLM API integracija** — jei naratyve nėra atsakymo, naudojama OpenAI API (per `curl`).
* **Botų autentifikacija** — admin vartotojas gali prisijungti prie `#admin` kanalo su slaptažodžu.
* **Komandos administratoriui**:

  * `!login <slaptažodis>` — prisijungimas.
  * `!stop` — sustabdyti botą.
  * `!ignore <nick>` — ignoruoti naudotoją.
  * `!unignore <nick>` — pašalinti iš ignoruojamų.
  * `!topic <tema>` — pakeisti temos naratyvą.
* **Apsauga nuo kitų botų** — botas ignoruoja žinutes iš naudotojų, kurių vardai prasideda `b` ir turi skaičius.
* **Shared memory ir semaforų naudojimas** — visi botai dalinasi log'ais ir ignoruojamų naudotojų sąrašu.
* **Gyvybingumo stebėjimas** (`I'm alive` žinutės) ir automatinis restartas, jei procesas neveikia.

---
