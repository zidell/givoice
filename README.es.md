# Givoice

[![CI](https://github.com/zidell/givoice/actions/workflows/ci.yml/badge.svg)](https://github.com/zidell/givoice/actions/workflows/ci.yml) [![License: PolyForm Perimeter](https://img.shields.io/badge/License-PolyForm%20Perimeter-blue.svg)](LICENSE)

[English](README.md) | [한국어](README.ko.md) | [中文](README.zh-CN.md) | [日本語](README.ja.md) | [Español](README.es.md)

[![Givoice transcribe una respuesta de voz y la pega en el chat](assets/demo.gif)](https://zidell.github.io/givoice/?lang=es)

> Givoice es un proyecto personal publicado de forma gratuita. Puedes usarlo libremente, pero no se aceptan sugerencias de funciones, informes de errores ni solicitudes de soporte. Si necesitas algo distinto, haz un fork y adáptalo. No puedes distribuirlo como un producto competidor.

Givoice es una aplicación de dictado que transcribe las grabaciones del micrófono y pega el texto resultante en el campo activo. Mantiene deliberadamente un conjunto pequeño de funciones y está implementada de forma nativa, con un objetivo de memoria en reposo de unos 20 MB. Puedes usar una API de OpenAI, ElevenLabs o Groq (Groq puede usarse gratis). No incluye un modelo propio.

## Funciones

- Una sola tecla sirve para ambos modos: púlsala brevemente y la grabación sigue hasta que vuelvas a pulsarla, o mantenla más de un segundo y la grabación termina al soltarla. Admite Escape para cancelar y límite de tiempo de grabación.
- Muestra el estado de grabación y transcripción, además del nivel de entrada en directo, en un pequeño widget situado por defecto en la parte central inferior de la pantalla, o bien oculto por completo.
- Aunque ocultes el widget, el icono de la barra de menús (bandeja) se vuelve rojo mientras grabas y naranja mientras transcribe.
- Permite cambiar el atajo, el idioma, el modelo, el volumen del sonido, la posición del widget de grabación y la pulsación automática de Enter en Configuración.
- Las **palabras de reconocimiento** mejoran la precisión con los nombres propios, y las **palabras de sustitución** (`buscar => reemplazar`) corrigen errores persistentes justo antes de pegar. Si escribes `[enter]` o `[cmd+k]` en la sustitución, esa tecla se pulsa de verdad en ese punto.
- Las grabaciones originales (WAV) se conservan para que un fallo de red o de la API no haga perder lo que dijiste. En Configuración eliges cuánto se guardan los registros y las grabaciones (1 hora, 1 día, 7 días o 30 días; 7 días por defecto) y los más antiguos se borran solos. **Carpeta de registros y grabaciones** en el menú las abre junto con el registro de diagnóstico. Las claves de API y el contenido transcrito nunca se escriben en los registros.
- Si el foco cambió y el resultado se perdió o acabó en otro sitio, elige **Pegar de nuevo** en la parte superior del menú para pegar el último resultado donde está ahora el cursor. El resultado solo se guarda en memoria hasta cerrar la app y el Enter automático no se repite.

## Por qué lo hice

Ya hay muchas aplicaciones de dictado. Tras probar varias opciones gratuitas y de pago, y leer experiencias de usuarios en Reddit, comprobé que los modelos STT locales aún no alcanzaban la precisión deseada. Para el uso diario, las API STT de OpenAI y ElevenLabs parecían las opciones más precisas y fiables. Las aplicaciones de pago a menudo costaban demasiado para lo que ofrecían, requerían correcciones frecuentes por exceso de funciones o consumían más de 100 MB de memoria en reposo. Algunas gratuitas no cumplían las expectativas de acabado o calidad de distribución.

## Vista previa

Las siguientes imágenes muestran el menú de control y el flujo de uso de la aplicación.

### Menú de control

| macOS | Windows |
| --- | --- |
| ![Menú de Givoice abierto desde la barra de menús de macOS](assets/screenshots/macos-menu-preview.png) | ![Menú de Givoice abierto desde la bandeja de Windows](assets/screenshots/windows-menu-preview.png) |

### Flujo de uso

| macOS | Windows |
| --- | --- |
| ![Givoice grabando, transcribiendo y pegando automáticamente en macOS](assets/screenshots/givoice-flow.gif) | ![Givoice grabando, transcribiendo y pegando automáticamente en Windows](assets/screenshots/givoice-windows-flow.gif) |

## Instalación

Consulta la [página de descargas de Givoice](https://zidell.github.io/givoice) para las descargas e instrucciones de instalación. Todos los archivos se publican en [GitHub Releases](https://github.com/zidell/givoice/releases) con un nombre fijo, y la página de descargas enlaza directamente a la versión más reciente. Cuando hay una versión nueva, la aplicación de macOS la ofrece y la instala si aceptas, y la de Ubuntu muestra una opción de descarga en el menú de la bandeja. En Windows, descarga el nuevo EXE desde la página de descargas.

| Sistema operativo | Archivo | Instalar o ejecutar |
| --- | --- | --- |
| macOS Apple Silicon | `Givoice-macos-arm64.dmg` | Abre el DMG y copia la aplicación a Aplicaciones |
| macOS Intel | `Givoice-macos-x64.dmg` | Abre el DMG y copia la aplicación a Aplicaciones |
| Windows 10/11 x64 | `Givoice-windows-x64.exe` | Ejecuta el EXE; no requiere instalación |
| Ubuntu 24.04+ amd64 | `Givoice-ubuntu-amd64.deb` | [Instalación nativa para Ubuntu](native/linux/README.md) |

## Primer uso

1. Abre **Configuración...** desde el icono de Givoice en la barra de menús o la bandeja y elige OpenAI, ElevenLabs o Groq en el selector superior. A la derecha del campo de clave aparece un único botón para crearla en el servicio seleccionado. El modelo predeterminado de Groq es `whisper-large-v3-turbo`.
2. En macOS, permite los permisos de Micrófono y **Ajustes del Sistema → Privacidad y seguridad → Accesibilidad**. En Windows, permite el acceso al micrófono para aplicaciones de escritorio en **Configuración → Privacidad y seguridad → Micrófono**. En Ubuntu, registra el atajo global y permite el control del teclado (pegado automático) en la pestaña Atajos / Permisos cuando lo pida el diálogo del sistema.
3. Coloca el cursor en el campo donde quieras escribir y mantén pulsada la tecla Command derecha (macOS), Alt derecha (Windows) o Ctrl+Alt+Space (Ubuntu) mientras hablas. Suelta la tecla para pegar la transcripción.

En Configuración puedes cambiar el atajo, el límite de tiempo (10, 20, 30 o 60 minutos; 30 de forma predeterminada), el idioma de reconocimiento, el volumen del sonido de inicio y el envío automático. Cuando está activado el envío automático, Givoice pulsa Enter después de pegar. Para escribir automáticamente en una aplicación de Windows ejecutada como administrador, es posible que Givoice también deba ejecutarse como administrador.

### Dictado continuo con la barra espaciadora

1. Coloca el cursor en el campo de texto. Pulsa el atajo de grabación y suéltalo en menos de un segundo. El widget debe seguir indicando que estás grabando.
2. Di una frase y pulsa solo la barra espaciadora. Tras insertar el texto, la grabación se reanuda sin sonido. Espera a que el widget vuelva a indicar que está grabando antes de hablar.
3. Repite el paso anterior para continuar. Tras la última frase, pulsa otra vez el atajo de grabación para insertarla y terminar. Esc cancela la grabación actual.

El envío automático pulsa Enter después de cada inserción. Desactívalo para redactar varias frases en el mismo campo.

¿Solo se inserta un espacio? Mantén visible el widget de grabación y suelta todas las teclas. Después de escribir o pulsar Tab, Retroceso o Supr, espera al menos un segundo antes de pulsar solo la barra espaciadora.

> Pregunta a tu agente «Consulta el archivo readme.txt de Givoice y mis atajos actuales. Explícame cómo dictar con la barra espaciadora sin cambiar mi configuración».

## Compatibilidad con Ubuntu

Además de las aplicaciones de macOS y Windows, Givoice ofrece una aplicación nativa para Ubuntu
compilada en C/GTK. Descarga el instalador `.deb` desde
[la última versión para Ubuntu](https://github.com/zidell/givoice/releases?q=linux-v&expanded=true); la compilación, la instalación y el uso se
explican en la [guía de Ubuntu](native/linux/README.md). Admite grabación con PipeWire/PulseAudio
y los tres servicios de transcripción, y en GNOME y KDE Plasma usa los portales del escritorio para
los atajos globales y el pegado automático. En escritorios sin los portales necesarios, graba con el
botón de la aplicación y copia el resultado para pegarlo.

## Proveedores de STT

En macOS/Windows se elige el motor en Configuración y se conservan la clave y el modelo de cada servicio. Ubuntu y las configuraciones antiguas siguen eligiendo el proveedor según el prefijo de la clave.

| Proveedor | Prefijo de clave de API | Modelo predeterminado |
| --- | --- | --- |
| OpenAI | `sk-` | `gpt-transcribe` |
| ElevenLabs | `sk_` | `scribe_v3` |
| Groq | `gsk_` | `whisper-large-v3-turbo` |

Groq usa una API de transcripción compatible con OpenAI. Selecciona Groq y utiliza el botón para crear una clave en Configuración; después de introducirla podrás cargar la lista de modelos.

### Obtener una clave de API

Pega una clave creada siguiendo estos pasos en **Configuración... → Clave de API** de Givoice y pulsa **Actualizar**. Trata la clave como una contraseña: no la compartas ni la publiques.

La forma de crear una clave difiere según el servicio. Una suscripción a ChatGPT es independiente de la facturación de OpenAI API, y ElevenLabs requiere un Full Seat para crear una clave de API personal. Groq es la opción más sencilla para empezar gratis, pero su nivel gratuito tiene límites de uso y de velocidad.

#### OpenAI

1. Inicia sesión o crea una cuenta en la [página de claves de API de OpenAI](https://platform.openai.com/api-keys).
2. Configura un método de pago o créditos de API en **Billing** de API Platform. Una suscripción a ChatGPT Plus o Pro por sí sola no incluye uso de API.
3. Elige el proyecto que usarás. Los usuarios individuales pueden conservar el proyecto predeterminado.
4. Pulsa **Create new secret key**, asígnale un nombre y crea la clave.
5. Copia la clave `sk-…` mostrada en Givoice.

Las claves de OpenAI API se crean por proyecto; los permisos y límites de uso se administran en los ajustes del proyecto. [Guía oficial de OpenAI](https://help.openai.com/en/articles/9186755)

#### ElevenLabs

1. Inicia sesión o crea una cuenta en la [página de claves de API de ElevenLabs](https://elevenlabs.io/app/developers/api-keys).
2. Confirma que dispones del **Full Seat** necesario para crear una clave de API personal. De lo contrario, necesitarás el plan o ajuste del administrador del espacio de trabajo correspondiente.
3. Crea una clave en la lista de claves de API personales y asígnale un nombre reconocible.
4. Copia la clave `sk_…` resultante en Givoice.

Las claves personales se pueden crear y renovar en los ajustes de claves de API personales. [Guía oficial de ElevenLabs](https://elevenlabs.io/docs/overview/administration/workspaces/api-keys)

#### Groq

1. Inicia sesión o crea una cuenta en la [página de claves de API de Groq Console](https://console.groq.com/keys). Se pueden crear claves en el nivel gratuito.
2. Si es la primera vez, crea un proyecto o selecciona el predeterminado en el selector de proyectos.
3. Pulsa **Create API Key**, asígnale un nombre y crea la clave.
4. Copia la clave `gsk_…` resultante en Givoice.

Las claves de Groq pertenecen al proyecto seleccionado y el nivel gratuito tiene límites de solicitudes y procesamiento de audio. Para pasar al nivel Developer de pago con límites mayores se necesita un método de pago. [Guía de proyectos de Groq](https://console.groq.com/docs/projects), [guía de facturación](https://console.groq.com/docs/billing-faqs)

## Solución de problemas

Puedes consultar el estado y los errores en el menú de la barra de menús o de la bandeja. **Carpeta de registros y grabaciones** abre la carpeta con el registro de diagnóstico (`debug.log`) y las grabaciones originales (`recording-*.wav`).

- macOS: `~/Library/Application Support/givoice/logs/`
- Windows: `%APPDATA%\givoice\logs\`
- Ubuntu: `~/.local/share/givoice/logs/` (o `$XDG_DATA_HOME/givoice/logs/`)
- Ejecuciones de desarrollo: `dist-native/logs/`

El [aviso de privacidad](docs/privacy.md) explica cómo se envía el audio y se almacenan las claves de API. El código fuente está disponible bajo la [PolyForm Perimeter License 1.0.0](LICENSE): puedes usarlo y modificarlo, pero no distribuir un producto competidor, ni siquiera gratis. Las extensiones de KWin y GNOME Shell usan la [GPL](LICENSE.GPL-3.0). Las versiones publicadas antes de este cambio siguen bajo la GPLv3.
