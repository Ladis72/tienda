#include "conexion.h"
#include "configuracion.h"
#include "login.h"
#include "tienda.h"
#include "dialogasistenteinstalacion.h"

#include <QApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QIcon>
#include <QLocale>

/**
 * @brief Filtro global de eventos que fuerza el punto (.) como separador
 *        decimal en todos los QDoubleSpinBox de la aplicación sin alterar el
 *        idioma español del resto de controles (como calendarios o fechas).
 */
class FiltroDecimalPuntoDoubleSpinBox : public QObject
{
public:
    explicit FiltroDecimalPuntoDoubleSpinBox(QObject *parent = nullptr)
        : QObject(parent), m_localePunto(QLocale::c())
    {
        // Omitir separadores de miles para evitar ambigüedad al editar precios
        m_localePunto.setNumberOptions(QLocale::OmitGroupSeparator);
    }

protected:
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() == QEvent::Polish) {
            if (auto *spin = qobject_cast<QDoubleSpinBox *>(obj)) {
                spin->setLocale(m_localePunto);
            }
        }
        return QObject::eventFilter(obj, event);
    }

private:
    QLocale m_localePunto;
};

Configuracion *conf;
int main(int argc, char *argv[])
{
    QApplication a(argc, argv);

    // Forzar el punto como separador decimal en todos los QDoubleSpinBox
    FiltroDecimalPuntoDoubleSpinBox filtroDecimal(&a);
    a.installEventFilter(&filtroDecimal);

    // Establecer el icono global de la aplicación para todas las ventanas y diálogos
    a.setWindowIcon(QIcon(":/imagenes/Solo_Logo.svg"));

    // Fijar el directorio de trabajo en el directorio base compartido (p. ej. /opt/tienda)
    // para que las rutas relativas de imágenes y documentos funcionen desde cualquier lanzador
    QDir::setCurrent(Configuracion::rutaDirectorioBase());

    // Aplicar hoja de estilo global
    QFile styleFile(":/documentos/style.qss");
    if (styleFile.open(QFile::ReadOnly)) {
        QString styleSheet = QLatin1String(styleFile.readAll());
        a.setStyleSheet(styleSheet);
    }

    conf = new Configuracion;
    
    // Si no se puede establecer la conexión inicial (por falta de tienda.ini o error)
    while (!createConnection()) {
        DialogAsistenteInstalacion asistente;
        if (asistente.exec() == QDialog::Accepted) {
            // Reintentar la conexión con los nuevos parámetros guardados
            continue;
        } else {
            return 0; // El usuario canceló la instalación
        }
    }

    // Requerir autenticación previa antes de abrir la aplicación
    Login login;
    if (login.exec() != QDialog::Accepted) {
        return 0; // Si se pulsa Escape, Cancelar o se cierra la ventana, salir inmediatamente
    }

    Tienda w;
    w.show();

    return a.exec();
}

