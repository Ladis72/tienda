#ifndef DIRECTORIOS_H
#define DIRECTORIOS_H

#include <QDialog>
#include <QMap>
#include "base_datos.h"

namespace Ui {
class Directorios;
}

class Directorios : public QDialog
{
    Q_OBJECT

public:
    explicit Directorios(QWidget *parent = nullptr);
    ~Directorios();

private slots:
    void on_pushButtonAceptar_clicked();

    void on_toolButtonCseg_clicked();

    void on_toolButtonLogo_clicked();

    void on_toolButtonLogoFactura_clicked();

    void on_toolButtonImagenes_clicked();

    void on_toolButtonDocumentos_clicked();

private:
    Ui::Directorios *ui;
    baseDatos *base;
    QMap<QString, QString> listaDatos;

    void llenarListaBase(const QMap<QString, QString> &mapa);
    void cargarListaLineEdit();
    void cargalListaBase();
    QString rutaRelativa(QString directorio);
};

#endif // DIRECTORIOS_H
