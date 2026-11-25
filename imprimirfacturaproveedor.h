#ifndef IMPRIMIRFACTURAPROVEEDOR_H
#define IMPRIMIRFACTURAPROVEEDOR_H

#include <QObject>
#include <QString>
#include <QStringList>
#include "base_datos.h"
#include "configuracion.h"

extern Configuracion *conf;

/**
 * @brief Clase para generar e imprimir en PDF facturas y albaranes de proveedores.
 */
class imprimirFacturaProveedor
{
public:
    /**
     * @brief Constructor: genera el documento PDF y lo abre con el visor predeterminado.
     * @param tienda Nombre de la tienda o conexión.
     * @param cabecera Lista con datos del encabezado (opcional si se consulta por idFactura).
     * @param idFactura Número de documento (factura o albarán).
     * @param tipoDoc Tipo de documento ("facturas", "albaranes" o vacío para autodetección).
     */
    imprimirFacturaProveedor(QString tienda, QStringList cabecera, QString idFactura, QString tipoDoc = QString());

private:
    baseDatos base;
};

#endif // IMPRIMIRFACTURAPROVEEDOR_H
