#ifndef CONFIGURACIONOTROS_H
#define CONFIGURACIONOTROS_H

#include <QDialog>
#include "base_datos.h"
#include "woocommerceclient.h"

namespace Ui {
class ConfiguracionOtros;
}

class ConfiguracionOtros : public QDialog
{
    Q_OBJECT

public:
    explicit ConfiguracionOtros(QWidget *parent = 0);
    ~ConfiguracionOtros();

    /// @brief Abre directamente la pestaña de configuración de WooCommerce.
    void seleccionarPestanaWooCommerce();

private slots:
    void on_pushButtonAceptar_clicked();
    void on_pushButtonProbarOllama_clicked();
    void on_pushButtonSincronizarNube_clicked();
    void on_pushButtonProbarWooCommerce_clicked();

private:
    /// @brief Recoge la configuración WooCommerce actual desde los controles de la pestaña.
    WooCommerceConfig recogerConfigWooCommerce() const;

    Ui::ConfiguracionOtros *ui;
    baseDatos base; // Instancia directa de la clase baseDatos para evitar punteros sin inicializar
    WooCommerceClient *m_wcClient; // Cliente para pruebas de conexión en vivo
};

#endif // CONFIGURACIONOTROS_H
