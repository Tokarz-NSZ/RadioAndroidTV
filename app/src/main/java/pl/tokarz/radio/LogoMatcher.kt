package pl.tokarz.radio

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.text.Normalizer
import java.util.Locale

class LogoMatcher(private val context: Context) {
    private var cachedLogoFiles: List<LogoFile>? = null

    suspend fun findLogo(stationName: String): String? = withContext(Dispatchers.IO) {
        val logos = cachedLogoFiles ?: context.assets.list("logos")
            ?.filter { it.endsWith(".png", ignoreCase = true) }
            ?.map { fileName ->
                LogoFile(
                    fileName = fileName,
                    displayName = fileName.substringBeforeLast('.')
                        .replace('_', ' ')
                        .replace('.', ' ')
                        .lowercase(Locale.ROOT),
                )
            }
            .orEmpty()
            .also { cachedLogoFiles = it }

        if (stationName.isBlank()) {
            return@withContext logos.firstOrNull { it.fileName.equals("Eska_Rock.png", ignoreCase = true) }?.fileName
                ?: logos.firstOrNull { it.displayName.contains("eskarock") }?.fileName
        }

        val station = StationName(stationName)

        orderedLogoFragments.forEach { fragment ->
            if (station.matches(fragment)) {
                findLogoFileForFragment(logos, fragment)?.let { return@withContext it.fileName }
            }
        }

        null
    }

    private fun findLogoFileForFragment(logos: List<LogoFile>, fragment: String): LogoFile? {
        val fragmentNorm = fragment.stripPolish().onlyAlphaNum()
        return logos.firstOrNull { it.normalized == fragmentNorm }
            ?: logos
                .filter { it.normalized.contains(fragmentNorm) }
                .minByOrNull { it.normalized.length }
    }

    private data class LogoFile(
        val fileName: String,
        val displayName: String,
    ) {
        val normalized: String = displayName.stripPolish().onlyAlphaNum()
    }

    private class StationName(rawName: String) {
        private val lower = rawName.lowercase(Locale.ROOT)
        private val stripped = lower.stripPolish()
        private val normalized = stripped.onlyAlphaNum()
        private val withoutRadio = normalized.removePrefix("radio")
        private val maxThreeWords = lower.maxThreeWords().stripPolish().onlyAlphaNum()

        fun matches(fragment: String): Boolean {
            val logoNorm = fragment.stripPolish().onlyAlphaNum()
            if (logoNorm.isEmpty()) return false

            val logoNoRadio = logoNorm.removePrefix("radio")
            return normalized.contains(logoNorm) ||
                withoutRadio.contains(logoNorm) ||
                maxThreeWords.contains(logoNorm) ||
                logoNorm.contains(normalized) ||
                maxThreeWords.contains(logoNoRadio)
        }
    }

    private companion object {
        val orderedLogoFragments = listOf(
            "polskie radio kierowcow",
            "akademickie radio luz",
            "polskie radio czworka",
            "polskie radio jedynka",
            "radio wroclaw kultura",
            "polskie radio chopin",
            "polskie radio dwojka",
            "polskie radio trojka",
            "polskie radio bialystok",
            "radio szczecin extra",
            "twoja polska stacja",
            "radio echo chicago",
            "radio zielona gora",
            "bezpieczna podroz",
            "polskie radio pik",
            "radio kielce folk",
            "rock radio polska",
            "radio bartoszyce",
            "off radio krakow",
            "polskie radio 24",
            "radio dla ciebie",
            "radio kierowcow",
            "radio andrychow",
            "radio bogatynia",
            "radio jutrzenka",
            "radio ostrowiec",
            "radio sochaczew",
            "radio czworka",
            "radio dwojka",
            "radio jedynka",
            "radio trojka",
            "muzyczne radio",
            "aniol beskidow",
            "radio dzieciom",
            "radio imperium",
            "radio muzyczne",
            "radio nadzieja",
            "radio odolanow",
            "radio victoria",
            "radio wrzesnia",
            "zlote przeboje",
            "radio akadera",
            "radio bogoria",
            "radio centrum",
            "radio express",
            "radio gniezno",
            "radio kaszebe",
            "radio piekary",
            "radio profeto",
            "radio rodzina",
            "radio silesia",
            "radio vanessa",
            "radio weekend",
            "niepokalanow",
            "radio opole 2",
            "radio kampus",
            "radio leliwa",
            "radio lublin",
            "radio maryja",
            "radio opatow",
            "radio parada",
            "radio plonsk",
            "radio pogoda",
            "radio rekord",
            "radio slupsk",
            "radio strefa",
            "radio sudety",
            "radio zachod",
            "radio zodiak",
            "rewal stacja",
            "trendy radio",
            "rewalstacja",
            "disco radio",
            "nasze radio",
            "radio afera",
            "radio disco",
            "radio freee",
            "radio hobby",
            "radio index",
            "radio kolor",
            "radio naklo",
            "radio racja",
            "radio tczew",
            "radio warta",
            "rmf classic",
            "twoje radio",
            "wasze radio",
            "radiofonia",
            "orthodoxia",
            "eska rock",
            "radio eska",
            "radio alex",
            "radio doxa",
            "radio elka",
            "radio fama",
            "radio fara",
            "radio fest",
            "radio fiat",
            "radio glos",
            "radio jard",
            "jasna gora",
            "radio jura",
            "radio mega",
            "nowy swiat",
            "radio nuta",
            "radio nysa",
            "radio park",
            "radio plus",
            "traffic fm",
            "radio wawa",
            "radio wnet",
            "radio znin",
            "weekend fm",
            "antyradio",
            "chillizet",
            "meloradio",
            "italo4you",
            "zetchilli",
            "pop radio",
            "radio 357",
            "ain karim",
            "radio ccm",
            "radio gra",
            "radio oko",
            "radio ony",
            "radio ram",
            "radio rdn",
            "radio rsc",
            "radio sud",
            "radio tok fm",
            "radio via",
            "radio zak",
            "radio zet",
            "rmf maxxx",
            "mc radio",
            "norda fm",
            "radio 90",
            "bayer fm",
            "radio em",
            "radio emaus",
            "radio zw",
            "rmf maxx",
            "super fm",
            "muzo fm",
            "open fm",
            "radio 5",
            "radio 7",
            "bon ton",
            "radio q",
            "radio eska 2",
            "lem fm",
            "radio tok fm",
            "vox fm",
            "rmf fm",
            "uwm fm",
            "eska",
            "wnet",
            "rdc",
            "rmf",
            "zet",
            "radio hit",
            "radio warszawa",
            "radio wroclaw",
            "radio poznan",
            "radio opole",
            "radio kielce",
            "radio krakow",
            "radio gdansk",
            "radio gorzow",
            "radio szczecin",
            "radio rzeszow",
            "radio malbork",
            "radio olsztyn",
            "radio bielsko",
            "radio katowice",
            "radio lodz",
            "radio koszalin",
            "radio kolobrzeg",
            "radio poland",
            "radio pulawy",
            "radio mazowsze",
        )
    }
}

private fun String.stripPolish(): String {
    val normalized = Normalizer.normalize(this.lowercase(Locale.ROOT), Normalizer.Form.NFD)
    return normalized.replace(Regex("\\p{Mn}+"), "")
        .replace("\u0142", "l")
        .replace("\u0141", "l")
}

private fun String.onlyAlphaNum(): String =
    filter { it.isLetterOrDigit() }

private fun String.maxThreeWords(): String {
    val result = StringBuilder()
    var words = 0
    var inWord = false
    forEach { char ->
        if (char == ' ') {
            if (inWord) {
                words++
                if (words >= 3) return result.toString()
            }
            inWord = false
        } else {
            inWord = true
            result.append(char)
        }
    }
    return result.toString()
}
