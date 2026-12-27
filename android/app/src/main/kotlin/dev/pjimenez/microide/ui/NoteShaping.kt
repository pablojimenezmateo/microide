package dev.pjimenez.microide.ui

data class Shaped(val text: String, val start: Int, val end: Int)

enum class LinePrefix(val mark: String) { Heading("# "), Bullet("- "), Task("- [ ] ") }

private val linePrefix = Regex("""^(#{1,6} |[-*+] \[[ xX]] |[-*+] )""")

private fun isWrappedIn(text: String, start: Int, end: Int, mark: String): Boolean {
    val from = start - mark.length
    if (from < 0 || !text.startsWith(mark, from) || !text.startsWith(mark, end)) {
        return false
    }
    val one = mark.toSet().singleOrNull() ?: return true
    val around = minOf(text.substring(0, start).takeLastWhile { it == one }.length, text.substring(end).takeWhile { it == one }.length)
    return (around / mark.length) % 2 == 1
}

fun wrapSelection(text: String, start: Int, end: Int, mark: String): Shaped {
    val from = start - mark.length
    return if (isWrappedIn(text, start, end, mark)) {
        Shaped(text.removeRange(end, end + mark.length).removeRange(from, start), from, end - mark.length)
    } else {
        Shaped(text.substring(0, start) + mark + text.substring(start, end) + mark + text.substring(end), start + mark.length, end + mark.length)
    }
}

fun toggleLinePrefix(text: String, start: Int, end: Int, prefix: LinePrefix): Shaped {
    val from = text.lastIndexOf('\n', start - 1) + 1
    val to = text.indexOf('\n', end).let { if (it < 0) text.length else it }
    val lines = text.substring(from, to).split('\n')
    val removes = lines.all { marked(it) == prefix.mark }
    val shaped = lines.map { line ->
        val indent = line.takeWhile { it == ' ' || it == '\t' }
        val body = line.drop(indent.length).replaceFirst(linePrefix, "")
        if (removes) indent + body else indent + prefix.mark + body
    }
    val block = shaped.joinToString("\n")
    val first = (start + shaped.first().length - lines.first().length).coerceAtLeast(from)
    val last = (end + block.length - (to - from)).coerceAtLeast(first)
    return Shaped(text.replaceRange(from, to, block), first, last)
}

fun insertParagraph(text: String, start: Int, end: Int, paragraph: String): Shaped {
    val before = text.substring(0, start).trimEnd('\n')
    val after = text.substring(end).trimStart('\n')
    val head = if (before.isEmpty()) paragraph else "$before\n\n$paragraph"
    return Shaped("$head\n\n$after", head.length + 2, head.length + 2)
}

private fun marked(line: String): String =
    linePrefix.find(line.trimStart(' ', '\t'))?.value.orEmpty().replace(Regex("""\[[xX]]"""), "[ ]").replace(Regex("""^[*+]"""), "-")
