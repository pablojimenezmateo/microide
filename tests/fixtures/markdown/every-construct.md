---
title: Every construct
tags: [fixture, markdown]
---

# Heading One

Setext Two
----------

### Heading Three
#### Heading Four
##### Heading Five
###### Heading Six

A paragraph with *emphasis*, **strong**, ***both***, ~~struck~~, `inline code`,
a [link](https://example.com/docs "Title"), an autolink <https://example.org/x>,
a bare https://example.net/path_(1) URL, an escaped \*star\*, and a hard break  
on the next line.\
And one after a backslash break.

- bullet one
- bullet two
  1. numbered one
  2. numbered two
     - deep bullet
- [x] done task
- [ ] open task

3. starts at three
4. then four

> A quote line
> continued lazily
lazy line
> > Nested quote

***

```cpp
int main() { return 0; }
```

~~~mermaid
graph TD; A-->B;
~~~

    indented code line one

    indented code line three

| Left | Center | Right |
| :--- | :----: | ----: |
| a1 | **b1** | `c1` |
| a2 | b2 \| piped |
| a3 | b3 | c3 | extra |

![Diagram alt](attachments/diagram.png)

- ![Listed image](images/listed.png)

<details><summary>More</summary>text</details>

Entities stay: &amp; &lt; &copy; &#169;

Math stays: $E = mc^2$ and $$\int_0^1 x\,dx$$

Footnote reference[^1] stays.

[^1]: Footnote definition stays.

[ref]: https://example.com/reference
