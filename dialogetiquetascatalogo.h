#ifndef DIALOGETIQUETASCATALOGO_H
#define DIALOGETIQUETASCATALOGO_H

#include <QDialog>
#include <QSqlDatabase>

#include "configuracion.h"
#include "gestoretiquetascatalogo.h"
#include "woocommerceclient.h"

extern Configuracion *conf;

namespace Ui {
class DialogEtiquetasCatalogo;
}

/**
 * @brief Diálogo de gestión de etiquetas transversales de catálogo (WooCommerce)
 *        con soporte integrado de sinónimos/alias, detección léxica de duplicados
 *        y fusión transaccional.
 */
class DialogEtiquetasCatalogo : public QDialog {
  Q_OBJECT

public:
  explicit DialogEtiquetasCatalogo(QWidget *parent = nullptr);
  ~DialogEtiquetasCatalogo();

private slots:
  void on_btnRefrescar_clicked();
  void on_btnSincronizarWoo_clicked();
  void on_lineEditBuscar_textChanged(const QString &texto);
  void on_comboFiltroGrupo_currentIndexChanged(int index);
  void on_comboFiltroWeb_currentIndexChanged(int index);
  void on_tableWidgetEtiquetas_itemSelectionChanged();
  void on_lineEditNombre_textChanged(const QString &texto);
  void on_btnColor_clicked();
  void on_btnNueva_clicked();
  void on_btnGuardar_clicked();
  void on_btnEliminar_clicked();
  void on_btnAgregarAlias_clicked();
  void on_lineEditNuevoAlias_returnPressed();
  void on_listWidgetAlias_itemSelectionChanged();
  void on_btnEliminarAlias_clicked();
  void on_btnDetectarDuplicados_clicked();
  void on_tableWidgetDuplicados_itemSelectionChanged();
  void on_btnFusionarSeleccion_clicked();
  void on_btnFusionarManual_clicked();
  void on_btnMasivaBuscar_clicked();
  void on_btnMasivaAsignar_clicked();
  void on_btnMasivaQuitar_clicked();
  void on_btnCerrar_clicked();

private:
  Ui::DialogEtiquetasCatalogo *ui;
  WooCommerceClient *m_wcClient = nullptr;
  QString m_uuidSeleccionado;
  QString m_colorActual = QStringLiteral("#1976d2");
  QList<ParDuplicadoEtiqueta> m_paresDuplicados;

  QSqlDatabase obtenerDb() const;
  int obtenerIdTienda() const;
  void cargarGrupos();
  void cargarTablaEtiquetas(const QString &seleccionarUuid = QString());
  void cargarCombosFusionManual();
  void cargarCombosMasiva();
  void cargarAliasSeleccionado();
  void limpiarFormulario();
  void actualizarMuestraColor();
  void ejecutarFusionConConfirmacion(const QString &uuidOrigen,
                                     const QString &nombreOrigen,
                                     const QString &uuidDestino,
                                     const QString &nombreDestino);
  void subirTagsLocalesPendientes(int enlazadas, int porAlias, int importadas,
                                  int erroresRemotos);
};

#endif // DIALOGETIQUETASCATALOGO_H

