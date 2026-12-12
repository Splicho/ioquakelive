# Cómo colaborar

Gracias por tu interés en Quake Zero. El proyecto está abierto a toda la comunidad de Quake Live. Si quieres reportar un error, proponer una mejora o contribuir directamente al código, esta guía explica cómo hacerlo.

## Contenido

1. Reportar un error
2. Diferencias con Quake Live
3. Proponer una mejora
4. Enviar un pull request
5. Créditos
6. Seguridad
7. Licencia

## Reportar un error

Antes de abrir un issue, revisa si alguien ya lo reportó, incluyendo los issues cerrados. Es posible que el problema ya esté corregido para una próxima versión.

- Utiliza la plantilla **Reportar un error** y proporciona toda la información que puedas.
- Indica la versión del juego, tu sistema operativo, el renderer que utilizas y los pasos para reproducir el problema.
- Si necesitas proporcionar un registro del juego, escribe `/logfile 2` en la consola, reproduce el problema y adjunta la parte relevante de `baseqz/qconsole.log`. Revisa que no contenga información personal antes de compartirlo.
- Si te solicitamos información adicional, procura mantenerte al tanto del issue.

Para consultas relacionadas con la instalación, configuración o uso del cliente, utiliza el canal de soporte del [Discord de Quake Club](https://discord.gg/JKDWykm2Jy).

## Diferencias con Quake Live

Uno de los principales objetivos de Quake Zero es conservar la experiencia original de Quake Live, tanto en su jugabilidad como en su comportamiento y apariencia.

Si encuentras alguna diferencia, utiliza la plantilla **Diferencia con Quake Live**. Siempre que sea posible, acompaña el reporte con capturas, videos o una comparación entre ambos clientes utilizando la misma configuración.

## Proponer una mejora

Utiliza la plantilla **Proponer una mejora** y explica qué te gustaría incorporar o cambiar y por qué.

Estamos abiertos a nuevas funcionalidades, opciones de personalización, optimizaciones y mejoras de calidad de vida, siempre que respeten la jugabilidad original y la compatibilidad con Quake Live.

Las nuevas funcionalidades que alteren la experiencia original deben ser opcionales y permanecer desactivadas por defecto.

## Enviar un pull request

Los pull requests son bienvenidos. Cada aporte se revisa manualmente antes de integrarse, por lo que el proceso puede tomar algo de tiempo.

### Antes de empezar

- Si tienes pensado realizar un cambio importante, especialmente si afecta la jugabilidad, la apariencia o el funcionamiento del motor, abre un issue o coméntalo primero en Discord. Así podemos discutir la propuesta antes de que inviertas tiempo en desarrollarla.
- Para correcciones pequeñas, errores claramente identificados o cambios de documentación, puedes abrir un pull request directamente.

### Durante el desarrollo

- No incluyas archivos ni recursos originales de Quake Live, como `pak00.pk3` o cualquier archivo extraído de él.
- Prueba tus cambios antes de enviar el pull request. Las instrucciones de compilación están disponibles en el README del repositorio.

### Al abrir el pull request

- Crea una rama en tu fork y abre el pull request contra `main`.
- Mantén cada pull request centrado en un único cambio o conjunto de cambios relacionados.
- Describe qué modificaste, por qué y cómo lo probaste.
- Si el cambio es visual, incluye capturas de pantalla o un video.
- Puedes escribir en español o en inglés.

Durante la revisión podremos solicitar cambios o realizar pequeños ajustes para adaptar tu aporte al código del proyecto.

## Créditos

Los aportes aprobados se incorporan mediante commits independientes. Una vez integrados, el pull request se cierra con una referencia a los commits correspondientes y a la versión en la que estarán disponibles.

Por este motivo, GitHub puede mostrar el pull request como `Closed` en lugar de `Merged`. Esto no significa que el aporte haya sido rechazado.

Todos los colaboradores reciben sus correspondientes créditos en las notas de lanzamiento y en la sección Colaboradores del README. Las notas de lanzamiento también incluyen una referencia al pull request o issue original.

El trabajo y la autoría de cada colaborador serán reconocidos, incluso cuando sea necesario realizar ajustes antes de integrar su aporte.

## Seguridad

Si encuentras una vulnerabilidad o un problema de seguridad, no lo publiques en un issue.

Contacta por privado con `foresssst` a través del [Discord de Quake Club](https://discord.gg/JKDWykm2Jy) para que podamos revisar el problema y corregirlo antes de divulgarlo públicamente.

## Licencia

Quake Zero se distribuye bajo la GNU General Public License v2 (GPLv2).

Al enviar un pull request, aceptas que tu contribución se distribuya bajo la misma licencia. Asegúrate de tener los derechos necesarios sobre cualquier código o recurso que aportes.

---

# Contributing guidelines

Thanks for your interest in Quake Zero. The project is open to the entire Quake Live community. Whether you want to report a bug, suggest an improvement or contribute directly to the codebase, this guide explains how to get involved.

## Contents

1. Reporting a bug
2. Differences from Quake Live
3. Suggesting an improvement
4. Submitting a pull request
5. Credits
6. Security
7. License

## Reporting a bug

Before opening an issue, check whether someone has already reported it, including closed issues. The problem may already have been fixed for an upcoming release.

- Use the **Bug report** template and provide as much information as you can.
- Include your game version, operating system, renderer and the steps needed to reproduce the issue.
- If you need to provide a game log, enter `/logfile 2` in the console, reproduce the issue and attach the relevant part of `baseqz/qconsole.log`. Check for personal information before sharing it.
- If we ask for additional information, please keep an eye on the issue.

For help with installing, configuring or using the client, please use the support channel on the [Quake Club Discord](https://discord.gg/JKDWykm2Jy).

## Differences from Quake Live

One of Quake Zero's main goals is to preserve the original Quake Live experience, including its gameplay, behaviour and appearance.

If you notice any differences, use the **Difference from Quake Live** template. Whenever possible, include screenshots, videos or a comparison between both clients using the same settings.

## Suggesting an improvement

Use the **Feature request** template and explain what you would like to see added or changed, and why.

We're open to new features, customisation options, optimisations and quality-of-life improvements, as long as they respect the original gameplay and compatibility with Quake Live.

New features that change the original experience must be optional and disabled by default.

## Submitting a pull request

Pull requests are welcome. Every contribution is reviewed manually before being integrated, so the process may take some time.

### Before you start

- If you're planning a significant change, especially one affecting gameplay, visuals or engine behaviour, please open an issue or discuss it on Discord first. This gives us a chance to discuss the proposal before you spend time working on it.
- For small fixes, clearly identified bugs or documentation changes, feel free to open a pull request directly.

### While working on your contribution

- Do not include original Quake Live files or assets, such as `pak00.pk3` or anything extracted from it.
- Test your changes before submitting your pull request. Build instructions are available in the repository's README.

### When opening your pull request

- Create a branch in your fork and open the pull request against `main`.
- Keep each pull request focused on a single change or a set of related changes.
- Explain what you changed, why you changed it and how you tested it.
- For visual changes, include screenshots or a video.
- You can write in either Spanish or English.

During the review, we may request changes or make small adjustments to adapt your contribution to the project's codebase.

## Credits

Accepted contributions are integrated through separate commits. Once integrated, the pull request is closed with references to the corresponding commits and the release in which the changes will be available.

As a result, GitHub may display the pull request as `Closed` rather than `Merged`. This does not mean your contribution was rejected.

All contributors receive credit in the release notes and in the Contributors section of the README. Release notes also include a reference to the original pull request or issue.

Every contributor's work and authorship will be acknowledged, even when adjustments are needed before integrating their contribution.

## Security

If you discover a vulnerability or security issue, please do not report it through a public issue.

Contact `foresssst` privately through the [Quake Club Discord](https://discord.gg/JKDWykm2Jy) so we can investigate and address the issue before publicly disclosing it.

## License

Quake Zero is distributed under the GNU General Public License v2 (GPLv2).

By submitting a pull request, you agree to have your contribution distributed under the same license. Please ensure you have the necessary rights to any code or assets you contribute.
