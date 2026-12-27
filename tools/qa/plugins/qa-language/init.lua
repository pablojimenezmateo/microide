-- QA-only: a language described by a plugin alone -- its brackets, comment
-- markers and indentation -- with a virtual document, line decorations, an image
-- surface and processes started with an environment, for the `plugin-language`,
-- `plugin-paint` and `plugin-process-env` flows.
local ide = require("microide")

local LANG = "qalang"

return ide.plugin({
  id = "qa-language",
  capabilities = { process = { exec = true } },

  setup = function(ctx)
    ctx.brackets.add({
      language_id = LANG,
      pairs = { { "<", ">" } },
      auto_close = { { "<", ">" } },
      surround = { { "<", ">" } },
    })
    ctx.comments.add({ language_id = LANG, line = "%%", block_open = "%[", block_close = "]%" })
    ctx.indents.add({ language_id = LANG, indent_after_open = { "begin" }, dedent_on_close = { ">" } })

    ctx.virtual_documents.add({ id = "manual", language_id = LANG, content = "%% the manual\nbegin\n" })
    ctx.commands.add("qa.lang.manual", function()
      return tostring(ctx.workspace.open_file("virtual://qa-language/manual", 2, 1))
    end)

    ctx.commands.add("qa.lang.decorate", function(cmd_ctx, args)
      ctx.decorations.set("qa-plugins/paint.qalang", {
        text_styles = {
          { line = 1, start_col = 1, end_col = 6, underline = true, line_color = "#ff00ff" },
          { line = 2, whole_line = true, strike = true, line_color = "#00ffff" },
        },
        gutter_marks = {
          { line = 1, icon = "check", color = "#fe0102" }, { line = 2, icon = "bookmark", color = "#02fe01" },
          { line = 3, icon = "diamond", color = "#0102fe" }, { line = 4, icon = "dash", color = "#fefe03" },
        },
      })
      return "decorated"
    end)
    ctx.commands.add("qa.lang.undecorate", function() ctx.decorations.clear() return "cleared" end)

    ctx.commands.add("qa.lang.image", function()
      ctx.surface.set("image", {
        title = "QA image",
        preview = "bottom",
        raster = { format = "rgba8", width = 40, height = 40, bytes = string.rep("\17\201\94\255", 1600) },
        hit_regions = { { x = 0, y = 0, w = 40, h = 40, command = "qa.lang.image.hide" } },
      })
      return "shown"
    end)
    ctx.commands.add("qa.lang.image.hide", function() ctx.surface.clear("image") return "hidden" end)

    ctx.commands.add("qa.lang.env", function()
      local script = "printf '%s|%s|%s' \"$QA_ADDED\" \"${QA_FROM_THE_APP-unset}\" \"${PATH:+path}\""
      local env = { QA_ADDED = "two words", QA_FROM_THE_APP = false }
      local lines = {
        "inherited " .. ctx.process.run({ "sh", "-c", script }).stdout,
        "run " .. ctx.process.run({ "sh", "-c", script }, { env = env }).stdout,
      }
      for _, bad in ipairs({ { ["A=B"] = "x" }, { [1] = "x" }, { QA = true } }) do
        local ok, why = pcall(ctx.process.run, { "true" }, { env = bad })
        lines[#lines + 1] = "refused " .. tostring(not ok) .. " " .. tostring(why):gsub("^.-: ", "")
      end
      ctx.process.run_async({ "sh", "-c", script }, { env = env }, function(result)
        lines[#lines + 1] = "async " .. result.stdout
        ctx.files.write_text("qa-language-env.txt", table.concat(lines, "\n") .. "\n")
      end)
      return "ran"
    end)
  end,
})
