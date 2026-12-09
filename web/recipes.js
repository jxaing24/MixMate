// Amount arrays use hardware pump IDs: pump 1=water, pump 2=coffee, pump 3=milk.
// Class-project presets for regular brewed coffee. Amounts are mL.
const RECIPES = [
  { id: 'latte', name: 'Latte-style', amounts: [0, 15, 30] },
  { id: 'au-lait', name: 'Café au lait', amounts: [0, 22.5, 22.5] },
  { id: 'black', name: 'Black coffee', amounts: [15, 30, 0] },
  { id: 'light', name: 'Light & milky', amounts: [7.5, 12.5, 25] }
];
const INGREDIENTS = ['Water', 'Coffee', 'Milk'];
const POUR_ORDER = [1, 3, 2]; // Water, milk, coffee.
