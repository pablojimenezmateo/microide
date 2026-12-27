return {
  filetype = "qalang",
  files = { "\\.qalang$" },
  rules = {
    { pattern = "\\bbegin\\b", group = "keyword" },
  },
}
