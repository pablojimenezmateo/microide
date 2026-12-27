package dev.pjimenez.microide

fun functionsOf(source: String): Map<String, String> {
    val starts = Regex("""(?m)^(?:private\s+|internal\s+)?fun\s+(?:<[^>]+>\s+)?(\w+)""").findAll(source).toList()
    return starts.mapIndexed { at, start ->
        start.groupValues[1] to source.substring(start.range.first, starts.getOrNull(at + 1)?.range?.first ?: source.length)
    }.toMap()
}
