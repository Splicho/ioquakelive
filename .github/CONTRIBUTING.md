English · [Español](#contribuir-a-quake-zero)

# Contributing to Quake Zero

Quake Zero is a project I maintain with help from the Quake Club community. Every contribution is welcome, whether it's reporting bugs, suggesting improvements or contributing code directly.

## Before opening an issue

- Check whether a related issue already exists, including closed ones.
- Check whether the problem still happens on the latest stable release or preview.
- If you need help installing or using the game, you can visit the support channel on the [Quake Club Discord](https://discord.gg/JKDWykm2Jy).

## Reporting a bug

Use the **Bug report** form and include any information that could help me reproduce it.

If the game crashes, run `/logfile 2` in the console, reproduce the problem and attach the `baseqz/qconsole.log` file.

Screenshots, videos and configs also help a lot. Before sharing them, make sure they don't contain private information, such as `rconPassword` or `password`.

## Differences from Quake Live

One of Quake Zero's priorities is to preserve the behavior of the original Quake Live.

If you find a difference that isn't intentional, use the **Difference from Quake Live** form. If possible, compare both clients using the same settings.

## Suggesting an improvement

You can use the **Feature request** form to share your ideas.

Proposals that improve the game are welcome. If a feature changes the original behavior of Quake Live, the idea is to offer it as an option that is off by default, as long as it doesn't compromise competitive integrity or the game's compatibility.

## Pull requests

If you're planning a significant change, I recommend discussing it first in an issue or on Discord. That way we can talk about the proposal before you spend time implementing it.

For small fixes, you can open a PR directly.

- Keep each PR focused on a single change.
- Use `main` as the target branch.
- Explain what changes, why, and how you tested it.
- For visual changes, include a screenshot or a video.
- Don't include original Quake Live files or assets extracted from them.
- The code doesn't use comments; if something needs explaining, put it in the PR description.
- You can write in English or Spanish.

I personally review every PR and sometimes make a few adjustments before integrating it. A PR may show as *Closed* instead of *Merged* if the changes were integrated through a separate commit.

This doesn't mean your contribution was rejected. Authorship and credit are kept in the commits, the release notes and the README.

## Security

If you find a vulnerability, please don't publish it in an issue. See [SECURITY.md](SECURITY.md) to report it privately.

## License

Quake Zero is distributed under the GPL v2 license. By contributing to the project, you agree that your contributions will be distributed under the terms of this license.

---

# Contribuir a Quake Zero

Quake Zero es un proyecto que mantengo con ayuda de la comunidad de Quake Club. Cualquier aporte es bienvenido, ya sea reportando errores, proponiendo mejoras o contribuyendo directamente al código.

## Antes de abrir un issue

- Revisa si ya existe un issue relacionado, incluyendo los cerrados.
- Comprueba si el problema sigue ocurriendo en la última versión estable o preview.
- Si necesitas ayuda con la instalación o el uso del juego, puedes acudir al canal de soporte del [Discord de Quake Club](https://discord.gg/JKDWykm2Jy).

## Reportar un error

Utiliza el formulario **Reportar un error** e incluye toda la información que pueda ayudarme a reproducirlo.

Si el juego se cierra inesperadamente, ejecuta `/logfile 2` en la consola, reproduce el problema y adjunta el archivo `baseqz/qconsole.log`.

Las capturas, videos y configs también son de mucha ayuda. Antes de compartirlos, comprueba que no contengan información privada, como `rconPassword` o `password`.

## Diferencias con Quake Live

Una de las prioridades de Quake Zero es conservar el comportamiento de Quake Live original.

Si encuentras alguna diferencia que no sea intencional, utiliza el formulario **Diferencia con Quake Live**. En lo posible, compara ambos clientes utilizando la misma configuración.

## Proponer una mejora

Puedes utilizar el formulario **Proponer una mejora** para compartir tus ideas.

Las propuestas que mejoren el juego son bienvenidas. Si una función altera el comportamiento original de Quake Live, la idea es ofrecerla como una opción desactivada por defecto, siempre que no comprometa la integridad competitiva ni la compatibilidad del juego.

## Pull requests

Si tienes pensado trabajar en un cambio importante, te recomiendo comentarlo primero en un issue o en Discord. Así podemos discutir la propuesta antes de que inviertas tiempo en implementarla.

Para correcciones pequeñas, puedes abrir un PR directamente.

- Procura que cada PR se centre en un solo cambio.
- Utiliza `main` como rama de destino.
- Explica qué cambia, por qué y cómo lo probaste.
- Si el cambio es visual, incluye una captura o un video.
- No incluyas archivos originales de Quake Live ni recursos extraídos de ellos.
- El código no lleva comentarios; si algo necesita explicación, inclúyelo en la descripción del PR.
- Puedes escribir en español o inglés.

Reviso personalmente cada PR y, en ocasiones, hago algunos ajustes antes de integrarlo. Es posible que un PR aparezca como *Closed* en lugar de *Merged* si los cambios se integraron mediante un commit independiente.

Esto no significa que el aporte haya sido rechazado. La autoría y los créditos correspondientes se mantienen en los commits, las notas de lanzamiento y el README.

## Seguridad

Si encuentras una vulnerabilidad, evita publicarla en un issue. Consulta [SECURITY.md](SECURITY.md) para reportarla de forma privada.

## Licencia

Quake Zero se distribuye bajo la licencia GPL v2. Al contribuir al proyecto, aceptas que tus aportes se distribuyan bajo los términos de esta licencia.
