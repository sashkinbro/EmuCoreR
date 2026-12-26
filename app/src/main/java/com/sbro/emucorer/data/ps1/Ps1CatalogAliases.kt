// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data.ps1

/**
 * The title list and the catalog call some games differently (a subtitle, a publisher in front, the European
 * name). Guessing by similarity would give a sequel the cover of the first part, so the names are written down.
 */
internal object Ps1CatalogAliases {

    /** The catalog's name of the game, or null when nothing is known about this title. */
    fun catalogName(title: String): String? {
        val name = normalizeIdentityTitle(title)
        names[name]?.let { return it }
        return prefixes.firstNotNullOfOrNull { (prefix, replacement) ->
            name.takeIf { it.startsWith(prefix) && it.length > prefix.length }?.let { replacement + it.removePrefix(prefix) }
        }
    }

    private val prefixes = listOf(
        "disney pixar " to "",
        "disneys " to "disney s ",
        "nickelodeon " to "",
        "nick jr " to "",
        "fisher price " to "",
        "saban s " to "",
        "road track presents " to "",
        "ctr " to "",
        "007 " to "james bond 007 "
    )

    internal val names = mapOf(
        "100 star" to "100 Percent Star",
        "action man mission xtreme" to "Action Man: Operation Extreme",
        "akumajou dracula x gekka no yasoukyoku" to "Castlevania: Symphony of the Night",
        "ape escape la invasion de los monos" to "Ape Escape",
        "batman of the future return of the joker" to "Batman Beyond: Return of the Joker",
        "bloody roar 2 bringer of the new age" to "Bloody Roar 2",
        "bloody roar hyper beast duel" to "Bloody Roar",
        "brahma force" to "Brahma Force: The Assault on Beltlogger 9",
        "bubsy 3d furbitten planet" to "Bubsy 3D",
        "colony wars el sol rojo" to "Colony Wars: Red Sun",
        "command conquer alarmstufe rot" to "Command & Conquer: Red Alert",
        "command conquer alerte rouge" to "Command & Conquer: Red Alert",
        "crash bandicoot 3" to "Crash Bandicoot: Warped",
        "crash bandicoot 3 warped" to "Crash Bandicoot: Warped",
        "disney s donald duck quack attack" to "Disney's Donald Duck: Goin' Quackers",
        "disney s lilo stitch" to "Disney's Lilo & Stitch: Trouble in Paradise",
        "dracula the last sanctuary" to "Dracula 2: The Last Sanctuary",
        "dragon ball final bout" to "Dragon Ball GT: Final Bout",
        "driver 2" to "Driver 2: Back on the Streets",
        "driver you are the wheelman" to "Driver",
        "ehrgeiz god bless the ring" to "Ehrgeiz",
        "fifa 2000" to "FIFA 2000: Major League Soccer",
        "fifa 2001" to "FIFA 2001: Major League Soccer",
        "fifa soccer 2002" to "FIFA Soccer 2002: Major League Soccer",
        "final fantasy anthology final fantasy v" to "Final Fantasy Anthology",
        "final fantasy anthology final fantasy vi" to "Final Fantasy Anthology",
        "final fantasy chronicles chrono trigger" to "Final Fantasy Chronicles",
        "final fantasy chronicles final fantasy iv" to "Final Fantasy Chronicles",
        "final fantasy origins final fantasy ii" to "Final Fantasy Origins",
        "formula 1 97" to "Formula 1: Championship Edition",
        "future cop l a p d" to "Future Cop: LAPD",
        "gekido urban fighters" to "Gekido",
        "gex 3d enter the gecko" to "Gex: Enter the Gecko",
        "gex deep cover gecko" to "Gex 3: Deep Cover Gecko",
        "grand theft auto mission pack 1 london 1969" to "Grand Theft Auto: London 1969",
        "hexen" to "Hexen: Beyond Heretic",
        "hyakujuu sentai gaoranger" to "Hyakuju Sentai Gaoranger",
        "i q intelligent qube" to "Intelligent Qube",
        "international superstar soccer" to "ISS: International Superstar Soccer",
        "jungla de cristal trilogia 2 viva las vegas" to "Die Hard Trilogy 2: Viva Las Vegas",
        "lode runner" to "Lode Runner: The Legend Returns",
        "metal gear solid special missions" to "Metal Gear Solid: VR Missions",
        "millennium soldier expendable" to "Expendable",
        "need for speed porsche 2000" to "Need for Speed: Porsche Unleashed",
        "need for speed road challenge" to "Need for Speed: High Stakes",
        "ninpuu sentai hurricanger" to "Ninpu Sentai Hurricanger",
        "oddworld l exode d abe" to "Oddworld: Abe's Exoddus",
        "oddworld l odyssee d abe" to "Oddworld: Abe's Oddysee",
        "pac man world 20th anniversary" to "Pac-Man World",
        "parappa the rapper the hip hop hero" to "PaRappa the Rapper",
        "persona" to "Revelations: Persona",
        "re loaded the hardcore sequel" to "Re-Loaded",
        "ridge racer type 4" to "R4: Ridge Racer Type 4",
        "samurai shodown iii blades of blood" to "Samurai Shodown III",
        "shonen jump s one piece grand battle" to "One Piece: Grand Battle!",
        "spider man 2 la revanche d electro" to "Spider-Man 2: Enter Electro",
        "spyro 2 gateway to glimmer" to "Spyro 2: Ripto's Rage!",
        "syphon filter 2 conspiracion mortal" to "Syphon Filter 2",
        "syphon filter 3 sentencia final" to "Syphon Filter 3",
        "tactics ogre" to "Tactics Ogre: Let Us Cling Together",
        "thrasher skate and destroy" to "Thrasher Presents: Skate and Destroy",
        "tomb raider die chronik" to "Tomb Raider: Chronicles",
        "tomb raider ii starring lara croft" to "Tomb Raider II",
        "tomb raider iii les aventures de lara croft" to "Tomb Raider III: Adventures of Lara Croft",
        "tomb raider iv the last revelation" to "Tomb Raider: The Last Revelation",
        "tomb raider la revelation finale" to "Tomb Raider: The Last Revelation",
        "tomb raider sur les traces de lara croft" to "Tomb Raider: Chronicles",
        "v rally 97 championship edition" to "Need for Speed: V-Rally",
        "v rally championship edition 2" to "Need for Speed: V-Rally 2",
        "wu tang taste the pain" to "Wu-Tang: Shaolin Style",
        "x com enemy unknown" to "X-COM: UFO Defense",
        "x files the" to "The X-Files Game"
    )
}
