#ifndef ENLACETABLA_H
#define ENLACETABLA_H

#include <QModelIndex>
#include <QString>
#include <functional>

class QTableView;
class QWidget;

/**
 * @brief Tipos de fichas a las que puede navegar un enlace dentro de una tabla.
 */
enum class TipoFichaEnlace {
    Articulo,
    Cliente,
    Proveedor
};

/**
 * @brief Utilidades para convertir columnas de QTableView/QTableWidget en enlaces
 *        clicables hacia las fichas de Artículos, Clientes o Proveedores.
 */
namespace EnlaceTabla
{
    /**
     * @brief Comprueba si el identificador extraído es válido para abrir una ficha.
     */
    bool esIdValido(TipoFichaEnlace tipo, const QString &id);

    /**
     * @brief Abre el diálogo de ficha de artículo posicionado en el código indicado.
     */
    void abrirArticulo(const QString &codigo, QWidget *parent = nullptr);

    /**
     * @brief Abre el diálogo de ficha de cliente posicionado en el ID indicado.
     */
    void abrirCliente(const QString &idCliente, QWidget *parent = nullptr);

    /**
     * @brief Abre el diálogo de ficha de proveedor posicionado en el ID indicado.
     */
    void abrirProveedor(const QString &idProveedor, QWidget *parent = nullptr);

    /**
     * @brief Instala un enlace interactivo en la columna indicada usando una función extractora de ID.
     * @param view Vista de tabla (QTableView o QTableWidget).
     * @param colEnlace Índice de la columna cuyo texto se mostrará como enlace.
     * @param tipo Tipo de ficha a abrir al pulsar.
     * @param extractorId Función que devuelve el código/ID correspondiente a un índice de celda.
     * @param parentDialog Widget padre para el diálogo modal (si es nullptr, usa view->window()).
     */
    void instalar(QTableView *view,
                  int colEnlace,
                  TipoFichaEnlace tipo,
                  std::function<QString(const QModelIndex &)> extractorId,
                  QWidget *parentDialog = nullptr,
                  bool instalarDelegado = true);

    /**
     * @brief Sobrecarga de conveniencia cuando el código/ID está en otra columna de la misma fila.
     */
    void instalar(QTableView *view,
                  int colEnlace,
                  int colId,
                  TipoFichaEnlace tipo,
                  QWidget *parentDialog = nullptr,
                  bool instalarDelegado = true);

    /**
     * @brief Elimina todos los enlaces instalados previamente en la tabla dada.
     */
    void limpiar(QTableView *view);
}

#endif // ENLACETABLA_H
