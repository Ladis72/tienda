#ifndef BUSCARCLIENTE_H
#define BUSCARCLIENTE_H

#include "base_datos.h"

#include <QDialog>
#include <QSortFilterProxyModel>
#include <QSqlQuery>
#include <QSqlQueryModel>
#include <QSqlRecord>
#include <QString>
#include <utility>

/**
 * @brief Proxy de filtrado avanzado y multitérmino para la lista de clientes.
 *
 * Permite combinar simultáneamente una búsqueda rápida por palabras en todos
 * los campos y filtros específicos por nombre/apellidos, teléfono, NIF, email,
 * localidad/dirección/CP, clientes web (wc_customer_id > 0) y con descuento.
 */
class ProxyClientes : public QSortFilterProxyModel {
  Q_OBJECT
public:
  explicit ProxyClientes(QObject *parent = nullptr)
      : QSortFilterProxyModel(parent) {}

  /// Criterios activos de filtrado.
  struct Filtros {
    QString textoGlobal;
    QString nombre;
    QString telefono;
    QString nif;
    QString email;
    QString localidad;
    bool soloWeb = false;
    bool soloConDescuento = false;
  };

  /// Resuelve los índices de columna una vez cargado el modelo origen.
  void configurarColumnas(const QSqlRecord &rec);

  /// Actualiza todos los criterios y refresca el proxy.
  void establecerFiltros(const Filtros &filtros);

  /// Fuerza el re-evaluado de filas con la API moderna de Qt 6.
  void actualizar();

protected:
  bool filterAcceptsRow(int source_row,
                        const QModelIndex &source_parent) const override;

private:
  Filtros m_filtros;
  int m_colId = -1;
  int m_colNombre = -1;
  int m_colApellidos = -1;
  int m_colNif = -1;
  int m_colTel1 = -1;
  int m_colTel2 = -1;
  int m_colMail = -1;
  int m_colDir = -1;
  int m_colCp = -1;
  int m_colLocalidad = -1;
  int m_colProvincia = -1;
  int m_colDescuento = -1;
  int m_colNotas = -1;
  int m_colWcId = -1;

  QString leerColumna(int source_row, int col,
                      const QModelIndex &source_parent) const;
  static QString normalizarTelefono(const QString &tel);
};

namespace Ui {
class BuscarCliente;
}

class BuscarCliente : public QDialog {
  Q_OBJECT

public:
  explicit BuscarCliente(QWidget *parent, QSqlQuery query);
  ~BuscarCliente();
  void reject() override;

  /// Pre-rellena la búsqueda rápida y selecciona la primera coincidencia.
  void establecerFiltroInicial(const QString &texto);

  QString resultado;

private slots:
  void on_tableView_activated(const QModelIndex &index);
  void on_lineEdit_buscar_textChanged(const QString &arg1);
  void on_pushButtonLimpiarFiltros_clicked();
  void selectionChanged(const QModelIndex &current,
                        const QModelIndex &previous);

  void on_pushButtonCancelar_clicked();
  void on_pushButtonAceptar_clicked();

private:
  Ui::BuscarCliente *ui;
  QSqlQuery query;
  QSqlQueryModel modelo;
  ProxyClientes proxyModel;
  baseDatos base;

  void filtrar();
  void mostrarDetalles(const QModelIndex &index);
};

#endif // BUSCARCLIENTE_H
