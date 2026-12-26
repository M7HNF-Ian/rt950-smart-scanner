/* lang.h - Smart Scanner's on-screen text in English, Italian, German and Spanish (UTF-8).
 * The language is the app setting "lang" (System Settings > Apps): 0 English, 1 Italiano, 2 Deutsch, 3 Espanol.
 * Other languages are drawn with the asset fonts L11 / L14 (Barlow with the accented letters), English with the Dock's
 * standard fonts as before. Keep the words short: a tile is 54 px wide. Translations by Claude, to be checked by testers. */
#ifndef LANG_H
#define LANG_H

enum {
    /* status pill */
    S_SCAN, S_STOP, S_SIGNAL, S_PAUSE, S_HOLD,
    /* tile labels */
    S_SQUELCH, S_RESUME, S_DELAY, S_ZONES, S_MONOFF, S_WATCH, S_PRIORITY, S_MONITORS, S_TONESQL, S_AIRWAIT, S_ALERT, S_SKIPPED,
    /* tile values */
    S_CARR, S_TIME, S_HOLDV, S_ALL, S_SET, S_AUTO, S_ON, S_OFF, S_A_OFF, S_A_SCRN, S_A_BEEP, S_A_BOTH,
    /* how a watched channel is watched */
    S_LIVE, S_WAIT, S_TURNS, S_ROWOFF,
    /* row status */
    S_SETUP, S_SCANONLY, S_SAMECHIP, S_NOTCHK, S_ACTIVE, S_AGE_S, S_AGE_M, S_AGE_H, S_NOW, S_PREV, S_EARLIER, S_LAST,
    /* stations heard page */
    S_MENUGO, S_HOLDCLR, S_EXITBACK, S_HEARD, S_STATION1, S_STATIONS, S_NOTHING, S_FIRSTLAST, S_FIRST,
    /* screen off */
    S_SCREENOFF, S_ANYKEY,
    /* misc */
    S_NOSCAN, S_ZONE, S_DEMOLIST, S_DEMOCH, S_RPT,
    S_N
};

static const char *const LANG[4][S_N] = {
    {   /* English */
        "SCAN", "STOP", "SIGNAL", "PAUSE", "HOLD",
        "SQUELCH", "RESUME", "DELAY", "ZONES", "MON OFF", "WATCH", "PRIORITY", "MONITORS", "TONE SQL", "AIR WAIT", "ALERT", "SKIPPED",
        "CARR", "TIME", "HOLD", "ALL", "* set", "AUTO", "ON", "OFF", "OFF", "SCRN", "BEEP", "BOTH",
        "LIVE", "WAIT", "TURNS", "OFF",
        "setting up", "scan only", "same chip", "not checked", "ACTIVE", "%lus ago", "%lum ago", "%luh ago", "now", "PREV",
        "Earlier hits show here", "last %s %s",
        "MENU go to", "hold # clear", "EXIT back", "HEARD", "%d station", "%d stations", "Nothing heard yet",
        "First heard %s, last %s", "First heard %s",
        "SCREEN OFF", "ANY KEY WAKES",
        "no scan", "Zone %d", "Demo list", "demo channel", "rpt",
    },
    {   /* Italiano */
        "SCAN", "STOP", "SEGNALE", "PAUSA", "BLOCCO",
        "SQUELCH", "RIPRESA", "RITARDO", "ZONE", "NO MON", "ASCOLTO", "PRIORITÀ", "MONITOR", "TONO SQL", "ATT. AERO", "AVVISO", "SALTATI",
        "PORT", "TEMPO", "BLOC", "TUTTE", "* sel", "AUTO", "SÌ", "NO", "NO", "SCHER", "BIP", "TUTTI",
        "LIVE", "ATTESA", "TURNI", "SPENTO",
        "avvio", "solo scan", "stesso chip", "non letto", "ATTIVO", "%lus fa", "%lum fa", "%luh fa", "ora", "PREC",
        "Qui i segnali precedenti", "ultimo %s %s",
        "MENU vai a", "tieni # cancella", "EXIT indietro", "ASCOLTATI", "%d stazione", "%d stazioni", "Nessun ascolto finora",
        "Primo %s, ultimo %s", "Primo ascolto %s",
        "SCHERMO SPENTO", "UN TASTO LO RIACCENDE",
        "no scan", "Zona %d", "Lista demo", "canale demo", "rip",
    },
    {   /* Deutsch */
        "SCAN", "STOPP", "SIGNAL", "PAUSE", "HALTEN",
        "SQUELCH", "WEITER", "NACHLAUF", "ZONEN", "MON AUS", "MITHÖREN", "PRIORITÄT", "MONITORE", "TON-SQL", "FLUG WART", "ALARM", "ÜBERSPR.",
        "TRÄG", "ZEIT", "HALT", "ALLE", "* Wahl", "AUTO", "EIN", "AUS", "AUS", "BILD", "TON", "BEIDE",
        "LIVE", "WARTEN", "TURNUS", "AUS",
        "startet", "nur Scan", "gleicher Chip", "ungeprüft", "AKTIV", "vor %lus", "vor %lum", "vor %luh", "jetzt", "VORH",
        "Frühere Signale hier", "zuletzt %s %s",
        "MENU gehe zu", "# halten: löschen", "EXIT zurück", "GEHÖRT", "%d Station", "%d Stationen", "Noch nichts gehört",
        "Zuerst %s, zuletzt %s", "Zuerst gehört %s",
        "BILDSCHIRM AUS", "BELIEBIGE TASTE WECKT",
        "kein Scan", "Zone %d", "Demo-Liste", "Demo-Kanal", "Rel",
    },
    {   /* Español */
        "ESCANEO", "PARADO", "SEÑAL", "PAUSA", "FIJO",
        "SQUELCH", "REANUDAR", "RETARDO", "ZONAS", "SIN MON", "VIGILAR", "PRIORIDAD", "MONITORES", "TONO SQL", "ESP. AERO", "AVISO", "SALTADOS",
        "PORT", "TIEMPO", "FIJO", "TODAS", "* fija", "AUTO", "SÍ", "NO", "NO", "PANT", "BIP", "AMBOS",
        "VIVO", "ESPERA", "TURNOS", "APAG",
        "iniciando", "solo escaneo", "mismo chip", "sin revisar", "ACTIVO", "hace %lus", "hace %lum", "hace %luh", "ahora", "ANT",
        "Aquí verás los anteriores", "último %s %s",
        "MENU ir a", "mant. # borrar", "EXIT volver", "OÍDOS", "%d estación", "%d estaciones", "Nada oído aún",
        "Primero %s, último %s", "Primera vez %s",
        "PANTALLA APAGADA", "CUALQUIER TECLA LA ENCIENDE",
        "sin scan", "Zona %d", "Lista demo", "canal demo", "rep",
    },
};

#endif
