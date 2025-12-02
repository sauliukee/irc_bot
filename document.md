# unix25task3

## Apie projektą

Sukūriau IRC botą, kuris gali prisijungti prie kelių IRC kanalų vienu metu naudojant `fork()`. Botas sugeba atlikti įvairius veiksmus pagal kanalo temą, reaguoti į žinutes pagal paruoštus naratyvus arba naudodamas OpenAI API generuoti atsakymus.

**Pagrindinis mano bot’o nick yra `bsaei8778`**, kaip reikalaujama babcd1234 formos. Kadangi naudoju `fork()` keliems kanalams, kiti botai gauna trumpintas formas kaip `bsaei87u`, kurios išlaiko `b` prefiksą ir dalį mano ID. Taip ir laikomasi techninių IRC apribojimų ir užduoties struktūros.

Botas prisijungia prie keturių kanalų: `#unix`, `#linux`, `#space` ir `#admin`. Į kiekvieną kanalą prisijungia atskiras botas, o į `#admin` kanalą prisijungia pagrindinis botas su nick'u `bsaei8778`. Botas ignoruoja kitus botus, kurių nick'ai prasideda raide `b` ir tęsiasi skaičiais (`bxxx...`).

Logika: kai gaunama žinutė, pirmiausia ieškoma atsakymo naratyvų faile, o tik jei nerandama, siunčiama užklausa į OpenAI API.


## Funkcionalumai

* **Keli kanalai**: Botas sukuria atskirą procesą kiekvienam kanalui naudojant `fork()`.
* **Admin funkcijos** (naudojamos su `!` prefiksu):

  * `!login <slaptazodis123>` — autentifikacija.
  * `!topic <tema>` — pakeisti naratyvą.
  * `!ignore <nick>` — ignoruoti naudotoją.
  * `!unignore <nick>` — nustoti ignoruoti naudotoją.
  * `!stop` — sustabdyti botą.
* **Naratyvų pakrovimas** iš failų pagal kanalą.
* **Cross-channel notification**: jei žinutėje pamini kitą kanalą, botas tai pastebi ir informuoja.
* **Shared memory + semaforai**: naudojama žurnalo saugojimui ir user'io ignoravimo sąrašui.
* **Palaikymas gyvumo**: Periodiškai tikrina ar botai gyvi.
* **OpenAI API**: Jei nerandama atsakymo naratyvuose, siunčiama užklausa į OpenAI (GPT-3.5-turbo) per `https://api.openai.com/v1/chat/completions`.

## Technologijos

* Kalba: **C**
* Tinklai: **socket**, **select**
* Procesų valdymas: **fork**, **signal handling**
* IPC: **shared memory (shm)**, **semaphores (sem)**, **pipes**
* API integracija: **libcurl**, **jansson** (JSON parsing)

## Įdiegimas

Norint paleisti ant švarios VM (Debian 12 šablonas):

1. **Atnaujink paketų sąrašą ir įsidiek reikalingas bibliotekas:**

```bash
sudo apt update
sudo apt install -y gcc make git libcurl4-openssl-dev libjansson-dev build-essential

```

2. **Klonuoti repozitoriją:**

```bash
git clone https://git.mif.vu.lt/saei8778/unix25task3.git
cd unix25task3
```

3. **Paleidimas:**

```bash
make
make run
```


## Projekto iššūkiai ir sprendimai

* **Ollama integracija**: Bandyta naudoti Ollama lokaliam modelio paleidimui, tačiau VM buvo per mažai RAM.
* **TinyDolphin**: Bandžiau naudoti lengvesnį modelį `tinydolphin`, tačiau atsakymo laikas siekė 2-3 minutes — nepriimtina realiam pokalbių botui.
* **Timeout'ai ir quit'ai**: Paleidžiant kelis botus kartais įvykdavo `timeout` arba `quit` problemos, todėl buvo sukurta papildoma gyvumo tikrinimo sistema (`alive-checker`), kuri automatiškai perkrauna botus, jei jie nebeatsako per nustatytą laiką.
* **OpenAI API**: Nuspręsta naudoti OpenAI API, kuris buvo stabilus ir greitas.
* **Fork() ir resursų valdymas**: Sprendžiant procesų restartavimo mechanizmą buvo implementuotas alive-checker'is, kuris automatiškai perkrauna "nulūzusius" botus.
* **Botų nick struktūra**: Kad atitikti IRC apribojimus, naudojamas `bsaei8778` ir trumpintos versijos kaip `bsaei87u`.
* **Vienas failas**: Iš pradžių planavau skaidyti projektą į atskirus `.c` ir `.h` failus, tačiau dėl priklausomybių ir kitų nenumatytų problemų nusprendžiau palikti viską viename `bot.c` faile.
* **API raktas `apikey.txt` faile**: API raktą saugau nesaugiai faile `apikey.txt`, nes nesugalvojau, kaip geriau tai realizuoti per saugesnę aplinką.

## Papildoma informacija

* Repozitorija: [https://git.mif.vu.lt/saei8778/unix25task3.git](https://git.mif.vu.lt/saei8778/unix25task3.git)
* Projekto failai:

  * `bot.c` — visas kodo pagrindas.
  * `Makefile` — kompiliavimui ir paleidimui.
  * `document.md` — dokumentacija.
  * `config.txt`, `apikey.txt` — konfigūraciniai failai (lokalūs).
  * `narratives/` katalogas su tekstiniais naratyvais.


